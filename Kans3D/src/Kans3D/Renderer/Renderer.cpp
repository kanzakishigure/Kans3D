#include "kspch.h"
#include "Renderer.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "2D/SpritePlacement.h"
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <numeric>
#include <unordered_map>
#include <glm/gtc/packing.hpp>
#include "Kans3D/Asset/Importer/Texture/TextureSource.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Project/GamePackage.h"
#include "Kans3D/RHI/DeviceLost.h"
#include "Kans3D/RHI/PipelineKey.h"
#include "Kans3D/Renderer/2D/SpriteBatch.h"
#include "Kans3D/Renderer/2D/SpriteDeformation.h"
#include "Kans3D/Renderer/2D/SpriteLayout.h"
#include "Kans3D/Renderer/2D/TextRenderer.h"
#include "Kans3D/Renderer/2D/UIRenderer.h"
#include "Kans3D/Renderer/Passes/AutoExposurePass.h"
#include "Kans3D/Renderer/Passes/Fsr3Upscaler.h"
#include "Kans3D/Renderer/Shading/Pipeline/FrameUniforms.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"
#include "Kans3D/Renderer/Shading/Sources/SceneShaders.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/UI/UIInstance.h"
#include "Kans3D/VFX/VfxGpu.h"
#include "Kans3D/VFX/VfxWorld.h"
#include "Camera/CameraWork.h"
#include "Features/ParticleRenderFeature.h"
#include "Lighting/PlaneLighting.h"
#include "Lighting/ShadowMaps.h"
#include "Geometry/MeshLodSettings.h"
#include "Camera/PictureCamera.h"
#include "RayTracing/RayTracingScene.h"
#include "Features/RenderFeature.h"
#include "RenderFrame.h"
#include "RenderPipeline.h"
#include "Resource/MeshFactory.h"
#include "Shading/Pipeline/ViewPipeline.h"
namespace Kans
{
    namespace
    {
        // Replaces the facade's existing global white-texture owner. Explicit
        // application Init/Shutdown owns this lease; headless views own theirs.
        std::shared_ptr<Renderer> ApplicationRenderer;
    } // namespace
    std::shared_ptr<Renderer> Renderer::Acquire(std::shared_ptr<RenderHardware::Device> device)
    {
        if (!device)
            device = RenderHardware::GetSharedDevice();
        // Keep engine-module discovery above the hardware interface. Entries are
        // weak; the renderer's device lease prevents key reuse while it is live.
        static std::mutex                                                                 mutex;
        static std::unordered_map<const RenderHardware::Device*, std::weak_ptr<Renderer>> renderers;
        std::lock_guard<std::mutex>                                                       lock(mutex);
        for (auto it = renderers.begin(); it != renderers.end();)
            if (it->second.expired())
                it = renderers.erase(it);
            else
                ++it;
        auto& entry    = renderers[device.get()];
        auto  renderer = entry.lock();
        if (!renderer)
        {
            renderer = std::shared_ptr<Renderer>(new Renderer(std::move(device)));
            entry    = renderer;
        }
        return renderer;
    }
    Renderer::Renderer(std::shared_ptr<RenderHardware::Device> device) : m_Device(std::move(device)), m_Picker(m_Device)
    {
        m_Outline.SetDevice(m_Device);
    }
    Renderer::~Renderer() { RenderHardware::WaitForShutdown(*m_Device); }
    void Application::InitRenderer()
    {
        if (OffscreenSession::Current)
            Renderer::Init();
        else
            Renderer::Init(m_Window);
    }

    void Application::ShutdownRenderer() { Renderer::Shutdown(); }

    void Renderer::Init()
    {
        ApplicationRenderer = Acquire(RenderHardware::InitializeDevice(RenderHardware::GetBackend()));
    }
    void Renderer::Init(const Scope<Window>& window)
    {
        ApplicationRenderer = Acquire(RenderHardware::InitializeDevice(RenderHardware::GetBackend(), window.get()));
    }
    void Renderer::Shutdown()
    {
        ApplicationRenderer.reset();
        RenderHardware::ShutdownDevice();
    }
    Ref<Texture2D> Renderer::GetWhiteTexture()
    {
        if (!ApplicationRenderer)
            ApplicationRenderer = Acquire();
        auto& renderer = *ApplicationRenderer;
        if (!renderer.m_White)
        {
            TextureSpecification spec;
            spec.Width = spec.Height = 1;
            uint32_t pixel           = 0xffffffff;
            renderer.m_White         = Texture2D::Create(spec, Buffer(&pixel, sizeof(pixel)));
        }
        return renderer.m_White;
    }
    std::shared_ptr<RenderAssetCache> Renderer::AcquireAssetCache(AssetManager& assets)
    {
        auto& entry = m_AssetCaches[&assets];
        auto  lease = entry.Lease.lock();
        if (!lease)
        {
            entry.Cache = CreateScope<RenderAssetCache>(assets, m_Device);
            // The module owns the cache. Clients retain its module and membership,
            // not an independently owned cache. Last detach removes the manager
            // entry before the caller can destroy that manager; no cycle exists.
            lease = std::shared_ptr<RenderAssetCache>(
                entry.Cache.get(), [owner = shared_from_this(), manager = &assets](RenderAssetCache*) mutable {
                    owner->m_AssetCaches.erase(manager);
                    // Weak observers can retain the lease control block and its
                    // deleter. They must not retain the module or its GPU resources.
                    owner.reset();
                });
            entry.Lease = lease;
        }
        return lease;
    }
    namespace
    {
        using namespace RenderHardware;
        struct CaptureData
        {
            glm::mat4 Projection {1}, View {1};
            glm::vec4 Parameters {0};
        };
        Handle<RenderHardware::Shader> Build(Device& device, const char* name, const char* vertex, const char* fragment)
        {
            auto result = CreateInternalShader(device, name, vertex, fragment);
            if (auto* error = std::get_if<AssetError>(&result))
            {
                if (Log::GetCoreLogger())
                    CORE_ERROR("{}", error->Message);
                else
                    std::cerr << error->Message << std::endl;
                return {};
            }
            return std::get<Handle<RenderHardware::Shader>>(std::move(result));
        }
        template<class T>
        Handle<BindGroup> DrawGroup(Device&                         device,
                                    const Handle<BindGroupLayout>&  layout,
                                    const T&                        data,
                                    Handle<RenderHardware::Texture> texture = {},
                                    Handle<Sampler>                 sampler = {})
        {
            auto buffer = device.CreateBuffer({sizeof(T), BufferUsage::Uniform, MemoryUsage::Upload});
            buffer->Write(0, &data, sizeof(T));
            BindGroupDesc group;
            group.Layout = layout;
            group.Entries.push_back({0, buffer, 0, sizeof(T), {}, {}});
            if (texture)
                group.Entries.push_back({1, {}, 0, 0, std::move(texture), std::move(sampler)});
            return device.CreateBindGroup(group);
        }
        uint32_t Mips(uint32_t size)
        {
            uint32_t levels = 1;
            while (size > 1)
            {
                size >>= 1;
                ++levels;
            }
            return levels;
        }
    } // namespace

    RenderHardware::Handle<RenderHardware::Shader>
    Renderer::GetInternalProgram(const char* name, const char* vertex, const char* fragment)
    {
        auto& program = m_InternalPrograms[std::make_tuple(name, vertex, fragment)];
        if (!program)
            program = Build(*m_Device, name, vertex, fragment);
        return program;
    }
    const GpuMesh& Renderer::GetCube()
    {
        if (!m_Cube)
        {
            auto mesh = UploadMesh(MeshFactory::CreateCubeData(glm::vec3(2)), m_Device);
            if (auto* error = std::get_if<AssetError>(&mesh))
                throw std::runtime_error(error->Message);
            m_Cube = std::get<GpuMesh>(std::move(mesh));
        }
        return *m_Cube;
    }
    RenderHardware::Handle<RenderHardware::Pipeline> Renderer::CachedPipeline(const RenderHardware::PipelineDesc& desc)
    {
        auto  key   = RenderHardware::Detail::PipelineKey(desc);
        auto& shard = m_InternalPipelines[std::hash<std::string> {}(key) % m_InternalPipelines.size()];
        {
            std::shared_lock lock(shard.Mutex);
            auto             found = shard.Entries.find(key);
            if (found != shard.Entries.end() && found->second)
                return found->second;
        }
        std::unique_lock lock(shard.Mutex);
        auto&            pipeline = shard.Entries[std::move(key)];
        if (!pipeline)
            pipeline = m_Device->CreatePipeline(desc);
        return pipeline;
    }

    RenderHardware::PipelineDesc
    Renderer::ScenePipeline(const char* name, const char* vertex, const char* fragment, bool sampled)
    {
        using namespace RenderHardware;
        PipelineDesc desc;
        // GPU programs are device-module owned; CPU products are cached by InternalShader.
        auto program = GetInternalProgram(name, vertex, fragment);
        desc.Program = program;
        BindGroupLayoutDesc layout {0, {{0, BindingType::UniformBuffer}}};
        if (sampled)
            layout.Entries.push_back({1, BindingType::CombinedTextureSampler});
        desc.GroupLayouts           = {m_Device->CreateBindGroupLayout(layout)};
        desc.ColorFormats           = {Format::RGBA8Unorm, Format::RGBA8Unorm};
        desc.HasDepthStencil        = true;
        desc.DepthStencilFormat     = Format::Depth24Stencil8;
        desc.DepthStencil.DepthTest = true;
        desc.Rasterizer.Cull        = CullMode::None;
        // DeviceProjection already converts clip Y using the coordinate query.
        // The converted projection preserves the mesh's visual CCW facing.
        desc.Rasterizer.Front = FrontFace::CounterClockwise;
        BlendState blend;
        blend.WriteMask = 7;
        desc.Blends     = {blend, blend};
        return desc;
    }

    std::array<RenderHardware::Handle<RenderHardware::Texture>, 3>
    Renderer::GetMaterialEnvironment(const EnvironmentLighting& lighting, bool asynchronous)
    {
        using namespace RenderHardware;
        if (!m_IBLSampler)
        {
            SamplerDesc desc;
            desc.U = desc.V = desc.W = AddressMode::ClampToEdge;
            m_IBLSampler             = m_Device->CreateSampler(desc);
        }
        std::array<Handle<RenderHardware::Texture>, 3>       environment;
        const std::array<Handle<RenderHardware::Texture>, 3> maps {
            lighting.Maps.IrradianceMap, lighting.Maps.RadianceMap, lighting.BrdfLUT};
        for (size_t i = 0; i < 3; ++i)
        {
            const auto dimension = i == 2 ? TextureDimension::Texture2D : TextureDimension::Cube;
            if (maps[i])
                environment[i] = maps[i];
            else
            {
                if (m_BlackEnvironment[i])
                {
                    environment[i] = m_BlackEnvironment[i];
                    continue;
                }
                TextureDesc desc;
                if (i == 2)
                {
                    // Direct lighting uses directional albedo even in a scene with no sky.
                    constexpr uint32_t size = 128;
                    desc.Width = desc.Height = size;
                    desc.PixelFormat = Format::RGBA16Float;
                    desc.Usage = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::RenderTarget;
                    PipelineDesc pass;
                    pass.Program      = Shaders::Environment(3).Program(*this);
                    pass.GroupLayouts = {m_Device->CreateBindGroupLayout({0, {{0, BindingType::UniformBuffer}}})};
                    ConfigureEnvironment(pass, false, false);
                    if (asynchronous && !m_BrdfPipeline.valid())
                        m_BrdfPipeline = m_Device->CompilePipeline(pass);
                    if (asynchronous && m_BrdfPipeline.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                        return {};
                    auto        pending  = std::move(m_BrdfPipeline);
                    auto        pipeline = pending.valid() ? pending.get() : CachedPipeline(pass);
                    auto        lut      = m_Device->CreateTexture(desc);
                    CaptureData data;
                    data.Projection = DeviceTextureProjection(glm::mat4(1), m_Device->GetCoordinateConventions());
                    auto commands = m_Device->CreateCommandList();
                    RenderingDesc render;
                    render.Colors.push_back({lut});
                    commands->BeginRendering(render);
                    commands->SetViewport({0, 0, float(size), float(size)});
                    commands->BindPipeline(pipeline);
                    commands->BindGroup(DrawGroup(*m_Device, pass.GroupLayouts[0], data));
                    commands->Draw(4);
                    commands->EndRendering();
                    m_Device->Submit(commands);
                    environment[i] = m_BlackEnvironment[i] = lut;
                    continue;
                }
                desc.Dimension   = dimension;
                desc.PixelFormat = Format::RGBA32Float;
                desc.Usage     = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
                environment[i] = m_BlackEnvironment[i] = m_Device->CreateTexture(desc);
                const std::array<float, 4> black {0, 0, 0, 1};
                auto upload = m_Device->CreateBuffer({sizeof(black), BufferUsage::CopySource, MemoryUsage::Upload});
                upload->Write(0, black.data(), sizeof(black));
                auto copy = m_Device->CreateCommandList();
                for (uint32_t face = 0; face < (i == 2 ? 1u : 6u); ++face)
                    copy->CopyBufferToTexture(upload, 0, environment[i], {0, face});
                m_Device->Submit(copy);
            }
        }
        return environment;
    }

    std::shared_ptr<EnvironmentLighting> Renderer::UpdateEnvironment(const std::filesystem::path& path,
                                                                     EnvironmentPrecomputeSizes   sizes)
    {
        // Refresh in place so existing leases, including differently sized views,
        // observe a source edit. A failed refresh retains the last usable images.
        const auto source = std::filesystem::absolute(path).lexically_normal().generic_u8string();
        std::vector<EnvironmentPrecomputeSizes> variants;
        for (const auto& entry : m_Environments)
            if (std::get<0>(entry.first) == source && entry.second)
                variants.push_back({std::get<1>(entry.first),
                                    std::get<2>(entry.first),
                                    std::get<3>(entry.first),
                                    std::get<4>(entry.first)});
        for (auto variant : variants)
            if (variant.Cubemap != sizes.Cubemap || variant.Irradiance != sizes.Irradiance ||
                variant.Prefilter != sizes.Prefilter || variant.BrdfLUT != sizes.BrdfLUT)
                PrepareEnvironment(path, variant, true);
        return PrepareEnvironment(path, sizes, true);
    }

    std::shared_ptr<EnvironmentLighting> Renderer::PrepareEnvironment(const std::filesystem::path& path,
                                                                      EnvironmentPrecomputeSizes   sizes,
                                                                      bool                         refresh,
                                                                      Window*                      startup)
    {
        return PrepareEnvironment(path, sizes, refresh, startup, nullptr);
    }

    std::shared_ptr<EnvironmentLighting> Renderer::PrepareEnvironment(const std::filesystem::path&    path,
                                                                      EnvironmentPrecomputeSizes      sizes,
                                                                      bool                            refresh,
                                                                      Window*                         startup,
                                                                      StartupTask<EnvironmentPixels>* pending)
    {
        KANS_PROFILE_SCOPE("Prepare image-based lighting");
        using namespace RenderHardware;
        if (!sizes.Cubemap || !sizes.Irradiance || sizes.Prefilter < 16 || !sizes.BrdfLUT)
            throw std::invalid_argument("IBL sizes must be positive; prefilter needs five mips (at least 16 texels)");
        const auto key    = std::make_tuple(std::filesystem::absolute(path).lexically_normal().generic_u8string(),
                                            sizes.Cubemap,
                                            sizes.Irradiance,
                                            sizes.Prefilter,
                                            sizes.BrdfLUT);
        auto&      cached = m_Environments[key];
        if (cached && !refresh)
            return cached;
        // The asset decoder owns its stb configuration. Decode bottom-first rows,
        // then match the legacy HDR image's half-float quantization before sampling.
        TextureImportSettings settings;
        settings.FlipY        = true;
        settings.GenerateMips = false;
        auto decode           = [path, settings]() -> std::variant<TextureData, AssetError> {
#ifdef _WIN32
            if (auto game = GamePackage::Active())
            {
                auto name = path.lexically_normal()
                                .lexically_relative(KansFileSystem::GetExecutableDirectory())
                                .generic_u8string();
                if (path == KansFileSystem::GetResoucesFolder() / "Environment/sea_of_clouds_2k.hdr")
                    name = "Engine/Environment/sea_of_clouds_2k.hdr";
                try
                {
                    return ParseTextureBytes(path, game->Reader.Read(name, PackageKind::Environment), settings);
                }
                catch (const std::exception& error)
                {
                    return AssetError {AssetErrorCode::InvalidData, error.what()};
                }
            }
#endif
            return ParseTextureSource(std::filesystem::absolute(path), settings);
        };
        auto prepare = [decode] {
            EnvironmentPixels pixels;
            auto              decoded = decode();
            if (auto* error = std::get_if<AssetError>(&decoded))
            {
                pixels.Error = error->Message;
                return pixels;
            }
            const auto& source = std::get<TextureData>(decoded);
            if (source.Format != TexturePixelFormat::RGBA32Float)
            {
                pixels.Error = "Environment must be a floating-point HDR image";
                return pixels;
            }
            pixels.Width  = source.Width;
            pixels.Height = source.Height;
            auto& half    = pixels.Half;
            half.resize(size_t(pixels.Width) * pixels.Height * 4);
            for (size_t i = 0; i < half.size(); ++i)
            {
                const auto* bytes = source.Mips[0].Pixels.data() + i * 4;
                uint32_t    word  = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) |
                                    (uint32_t(bytes[3]) << 24);
                float       value;
                std::memcpy(&value, &word, sizeof(value));
                // A sun disk in a Radiance image can exceed binary16. Infinite
                // samples contaminate the whole irradiance convolution and tone map.
                half[i] = glm::packHalf1x16(std::isfinite(value) ? std::clamp(value, 0.f, 65504.f) : 0.f);
            }
            return pixels;
        };
        EnvironmentPixels pixels;
        if (pending)
        {
            if (!pending->Poll(prepare, pixels))
                return {};
        }
        else
            pixels = RunStartupWork(startup, prepare);
        if (pixels.Error)
        {
            if (Log::GetCoreLogger())
                CORE_ERROR("{}", *pixels.Error);
            else
                std::cerr << *pixels.Error << std::endl;
            return cached;
        }
        const uint32_t width = pixels.Width, height = pixels.Height;
        const auto&    half = pixels.Half;
        TextureDesc    hdrDesc;
        hdrDesc.Width       = width;
        hdrDesc.Height      = height;
        hdrDesc.PixelFormat = Format::RGBA16Float;
        hdrDesc.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
        auto hdr            = m_Device->CreateTexture(hdrDesc);
        auto upload =
            m_Device->CreateBuffer({half.size() * sizeof(uint16_t), BufferUsage::CopySource, MemoryUsage::Upload});
        upload->Write(0, half.data(), half.size() * sizeof(uint16_t));
        auto commands = m_Device->CreateCommandList();
        commands->CopyBufferToTexture(upload, 0, hdr);
        const auto& cube    = GetCube();
        auto        texture = [&](uint32_t size, uint32_t levels, TextureDimension dimension) {
            TextureDesc desc;
            desc.Width = desc.Height = size;
            desc.MipLevels           = levels;
            desc.Dimension           = dimension;
            desc.PixelFormat         = Format::RGBA16Float;
            desc.Usage = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::RenderTarget |
                         RenderHardware::TextureUsage::CopySource | RenderHardware::TextureUsage::CopyDestination;
            return m_Device->CreateTexture(desc);
        };
        // Match the angular pitch at the face center, rounding up to a power of two.
        uint32_t side = sizes.Cubemap;
        if (side == UINT32_MAX)
        {
            side = 16;
            while (side < 2048 && side * glm::pi<float>() < std::min(width, height * 2))
                side *= 2;
        }
        auto        sky        = texture(side, Mips(side), TextureDimension::Cube);
        auto        irradiance = texture(sizes.Irradiance, 1, TextureDimension::Cube);
        auto        prefilter  = texture(sizes.Prefilter, Mips(sizes.Prefilter), TextureDimension::Cube);
        auto        brdf       = texture(sizes.BrdfLUT, 1, TextureDimension::Texture2D);
        SamplerDesc sampling;
        sampling.V = sampling.W = AddressMode::ClampToEdge;
        auto panoramaSampler = m_Device->CreateSampler(sampling);
        sampling.U = AddressMode::ClampToEdge;
        auto sampler = m_Device->CreateSampler(sampling);
        auto pipeline           = [&](unsigned index, bool sampled, bool cube) {
            const auto   source = Shaders::Environment(index);
            const char*  name   = source.Label.c_str();
            PipelineDesc desc;
            auto         program = source.Program(*this);
            desc.Program         = program;
            if (!desc.Program)
                return Handle<Pipeline> {};
            BindGroupLayoutDesc layout {0, {{0, BindingType::UniformBuffer}}};
            if (sampled)
                layout.Entries.push_back({1, BindingType::CombinedTextureSampler});
            desc.GroupLayouts           = {m_Device->CreateBindGroupLayout(layout)};
            ConfigureEnvironment(desc, cube, true);
            return CachedPipeline(desc);
        };
        auto hdrPipeline        = pipeline(0, true, true);
        auto irradiancePipeline = pipeline(1, true, true);
        auto prefilterPipeline  = pipeline(2, true, true);
        auto brdfPipeline       = pipeline(3, false, false);
        if (!hdrPipeline || !irradiancePipeline || !prefilterPipeline || !brdfPipeline)
            return cached;
        const glm::vec3 directions[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        const glm::vec3 up[]         = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        CaptureData     data;
        data.Projection = DeviceTextureProjection(glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 10.0f),
                                                  m_Device->GetCoordinateConventions());
        std::map<uint32_t, Handle<RenderHardware::Texture>> depths;
        auto                                                depth = [&](uint32_t size) {
            auto& target = depths[size];
            if (!target)
            {
                TextureDesc desc;
                desc.Width = desc.Height = size;
                desc.PixelFormat         = Format::Depth24Stencil8;
                desc.Usage               = RenderHardware::TextureUsage::DepthStencil;
                target                   = m_Device->CreateTexture(desc);
            }
            DepthAttachment attachment;
            attachment.Target = target;
            attachment.Load   = LoadOp::Clear;
            return attachment;
        };
        auto capture = [&](const Handle<Pipeline>&                pass,
                           const Handle<RenderHardware::Texture>& target,
                           const Handle<RenderHardware::Texture>& source,
                           uint32_t                               mip,
                           float                                  roughness) {
            uint32_t size     = std::max(1u, target->GetDesc().Width >> mip);
            data.Parameters.x = roughness;
            for (uint32_t face = 0; face < 6; ++face)
            {
                data.View = glm::lookAt(glm::vec3(0), directions[face], up[face]);
                RenderingDesc render;
                render.Colors.push_back({target, {mip, face}, LoadOp::Clear, StoreOp::Store, {0.02f, 0.02f, 0.02f, 1}});
                render.Depth = depth(size);
                commands->BeginRendering(render);
                commands->SetViewport({0, 0, float(size), float(size)});
                commands->BindPipeline(pass);
                commands->BindGroup(DrawGroup(*m_Device, pass->GetDesc().GroupLayouts[0], data, source, source == hdr ? panoramaSampler : sampler));
                commands->BindVertexBuffers({{0, cube.Vertices, 0}});
                commands->BindIndexBuffer(cube.Indices, IndexType::Uint32);
                commands->DrawIndexed(cube.IndexCount);
                commands->EndRendering();
            }
        };
        capture(hdrPipeline, sky, hdr, 0, 0);
        commands->GenerateMips(sky);
        capture(irradiancePipeline, irradiance, sky, 0, 0);
        // Legacy prefilter renders exactly five roughness levels. The remaining allocated
        // levels are zero, as in the original allocation followed by mip generation.
        const std::array<uint16_t, 4> zero {0, 0, 0, 0};
        auto                          zeros = m_Device->CreateBuffer(
            {size_t(sizes.Prefilter) * sizes.Prefilter * sizeof(zero), BufferUsage::CopySource, MemoryUsage::Upload});
        std::vector<uint16_t> zeroPixels(size_t(sizes.Prefilter) * sizes.Prefilter * 4, 0);
        zeros->Write(0, zeroPixels.data(), zeroPixels.size() * sizeof(uint16_t));
        // Initialize lower levels explicitly; avoid generating over the rendered roughness levels.
        for (uint32_t mip = 5; mip < prefilter->GetDesc().MipLevels; ++mip)
            for (uint32_t face = 0; face < 6; ++face)
                commands->CopyBufferToTexture(zeros, 0, prefilter, {mip, face});
        for (uint32_t mip = 0; mip < 5; ++mip)
            capture(prefilterPipeline, prefilter, sky, mip, float(mip) / 4.0f);
        RenderingDesc render;
        // Share the sharp levels with mirrors. After convolution, place the four
        // GGX lobes at 64..8 so the full-resolution cube needs no duplicate.
        auto probeSky = sky;
        if (side >= 128 && sizes.Prefilter == 128 && (side & (side - 1)) == 0)
        {
            const auto offset = Mips(side) - Mips(128);
            // Preserve the box-filtered tail before GGX overwrites it. Even
            // 512 uniform rays need fewer than 10 texels per face axis.
            probeSky = texture(16, Mips(16), TextureDimension::Cube);
            for (uint32_t mip = 0; mip < Mips(16); ++mip)
                for (uint32_t face = 0; face < 6; ++face)
                    commands->CopyTexture(sky, {offset + 3 + mip, face}, probeSky, {mip, face});
            for (uint32_t mip = 1; mip <= 4; ++mip)
                for (uint32_t face = 0; face < 6; ++face)
                    commands->CopyTexture(prefilter, {mip, face}, sky, {offset + mip, face});
            prefilter = sky;
        }
        render.Colors.push_back({brdf});
        render.Depth = depth(sizes.BrdfLUT);
        commands->BeginRendering(render);
        commands->SetViewport({0, 0, float(sizes.BrdfLUT), float(sizes.BrdfLUT)});
        commands->BindPipeline(brdfPipeline);
        data.Projection = DeviceTextureProjection(glm::mat4(1), m_Device->GetCoordinateConventions());
        commands->BindGroup(DrawGroup(*m_Device, brdfPipeline->GetDesc().GroupLayouts[0], data));
        commands->Draw(4);
        commands->EndRendering();
        m_Device->Submit(commands);
        if (!cached)
            cached = std::make_shared<EnvironmentLighting>();
        cached->ProbeSky           = std::move(probeSky);
        cached->Skybox             = std::move(sky);
        cached->Maps.IrradianceMap = std::move(irradiance);
        cached->Maps.RadianceMap   = std::move(prefilter);
        cached->BrdfLUT            = std::move(brdf);
        ++m_EnvironmentPrecomputeCount;
        return cached;
    }

} // namespace Kans

namespace Kans
{
    static const MeshKey& SpriteQuad()
    {
        static const MeshKey quad = [] {
            MeshData data;
            for (auto uv : {glm::vec2(0), glm::vec2(1, 0), glm::vec2(1), glm::vec2(0, 1)})
                data.Vertices.push_back({{uv.x - .5f, uv.y - .5f, 0}, {0, 0, 1}, {uv.x, uv.y}});
            data.Indices = {0, 1, 2, 2, 3, 0};
            BuildSingleSection(data);
            return MeshKey(CreateRef<RuntimeMesh>(std::move(data)));
        }();
        return quad;
    }

    static MeshKey SpriteGeometry(const ViewSprite& sprite)
    {
        return sprite.Deformation ? MeshKey(sprite.Deformation->Geometry) : SpriteQuad();
    }

    template<class Emit>
    static void SpritePieces(const ViewSprite& sprite, Emit emit)
    {
        auto piece = [&](glm::vec4 box, glm::vec4 rect, glm::vec2 repeat) {
            // Flips reverse the UV direction, never the lit face.
            auto flip = [](float& first, float& last, float& start, float& end, float& count) {
                if (first <= last)
                    return;
                std::swap(first, last);
                if (count == 1)
                    std::swap(start, end);
                else
                    count = -count;
            };
            flip(box.x, box.z, rect.x, rect.z, repeat.x);
            flip(box.y, box.w, rect.y, rect.w, repeat.y);
            const glm::vec2 size(box.z - box.x, box.w - box.y);
            auto            transform = glm::translate(sprite.Transform, glm::vec3(glm::vec2(box) + size * .5f, 0));
            emit(glm::scale(transform, glm::vec3(size, 1)), rect, repeat);
        };
        if (sprite.Layout)
            SliceSprite(*sprite.Layout, sprite.UVRect, sprite.FlipX, sprite.FlipY, piece);
        else
        {
            auto rect = sprite.UVRect * sprite.TilingFactor;
            if (sprite.FlipX)
                std::swap(rect.x, rect.z);
            if (sprite.FlipY)
                std::swap(rect.y, rect.w);
            emit(sprite.Transform, rect, glm::vec2(1));
        }
    }

    static ViewMaterialResources SpriteBindings(const RenderView&             view,
                                                RenderAssetCache&             cache,
                                                AssetID                       material,
                                                AssetID                       page,
                                                bool&                         complete,
                                                bool                          blended = false,
                                                const std::array<AssetID, 3>& maps    = {},
                                                bool                          glow    = false,
                                                bool                          tiles   = false)
    {
        auto                       assigned = view.MaterialResources.find(material);
        const GpuMaterialBindings* bindings;
        const GpuShader*           shader;
        ViewMaterialResources      result;
        if (assigned != view.MaterialResources.end())
        {
            result.Shader = assigned->second.Shader;
            bindings      = assigned->second.Bindings.get();
            shader        = result.Shader.get();
        }
        else
        {
            const auto source = cache.GetAssetManager().Request<MaterialDataAsset>(material);
            if (!source.IsReady())
            {
                complete &= source.State != AssetLoadState::Loading;
                cache.GetAssetManager().RecordLoadIssue(material, MaterialDataAsset::GetStaticType(), source.Error);
                return {};
            }
            const auto id = source.Asset->GetData().Shader;
            if (!IsStandardShader(id))
            {
                const auto program = cache.GetAssetManager().Request<ShaderDataAsset>(id);
                if (!program.IsReady())
                {
                    complete &= program.State != AssetLoadState::Loading;
                    cache.GetAssetManager().RecordLoadIssue(id, ShaderDataAsset::GetStaticType(), program.Error);
                    return {};
                }
            }
            shader   = cache.GetShader(id);
            bindings = shader ? cache.GetMaterialBindings(material) : nullptr;
        }
        if (!shader || !bindings || !shader->Source() ||
            SpriteMaterialError(bindings->Render.AlphaMode, *shader->Source()))
            return {};
        auto copy = std::make_shared<GpuMaterialBindings>(bindings->Snapshot());
        copy->Group.reset();
        copy->Images.clear();
        copy->Render = SpriteRenderState(copy->Render);
        if (tiles)
            copy->TileSheets = {page, maps[0], maps[1], maps[2]};
        if (blended)
            copy->Render.AlphaMode = MaterialAlphaMode::Blend;
        if (glow)
            copy->Render.AlphaMode = MaterialAlphaMode::Additive;
        for (const auto& stage : shader->Source()->Reflection)
            for (const auto& resource : stage.Bindings)
                if (resource.Set == 1 && resource.Kind == ShaderBindingKind::CombinedImageSampler)
                {
                    AssetID image = page;
                    if (resource.Name != "BaseColorMap" && resource.Name != "kans_SpriteImage")
                    {
                        image = resource.Name == "NormalMap"    ? maps[0] :
                                resource.Name == "OcclusionMap" ? maps[1] :
                                resource.Name == "EmissiveMap"  ? maps[2] :
                                                                  AssetID {};
                        if (!image.IsValid())
                            continue;
                    }
                    auto found = std::find_if(copy->Textures.begin(), copy->Textures.end(), [&](const auto& entry) {
                        return entry.first == resource.Binding;
                    });
                    if (found == copy->Textures.end())
                        copy->Textures.emplace_back(resource.Binding, image);
                    else
                        found->second = image;
                }
        result.Bindings = std::move(copy);
        return result;
    }

    static void OrientSprite(ViewSprite& sprite, const RenderView& view)
    {
        if (sprite.Facing.Billboard == SpriteBillboard::Off)
            return;
        const auto original = sprite.EntityTransform.value_or(sprite.Transform);
        if (glm::determinant(original) == 0)
            return;
        const auto& camera   = view.Scene.sceneCamera;
        const auto  axes     = glm::transpose(glm::mat3(camera.viewMatrix));
        const bool  vertical = sprite.Facing.Billboard == SpriteBillboard::Vertical;
        const auto  toward =
            camera.camera.GetProjectionMatrix()[2][3] == 0.f ? axes[2] : camera.Position - glm::vec3(original[3]);
        const auto up          = vertical ? glm::vec3(original[1]) : glm::cross(toward, axes[0]);
        const auto pose        = FaceSprite(original, toward, up);
        sprite.Transform       = pose * glm::inverse(original) * sprite.Transform;
        sprite.EntityTransform = pose;
    }

    glm::mat4 PlaceSprite(ViewSprite& sprite, const RenderView& view)
    {
        auto source = sprite.EntityTransform.value_or(sprite.Transform);
        OrientSprite(sprite, view);
        if (sprite.PixelSnap.value_or(view.Picture.SnapSprites) && sprite.Color.a > 0)
        {
            const auto& eye = view.Scene.sceneCamera;
            const auto  vp  = eye.camera.GetProjectionMatrix() * eye.viewMatrix;
            if (sprite.Deformation || PictureVisible(vp * sprite.Transform))
            {
                const auto origin = sprite.Transform[3];
                SnapToPicture(sprite.Transform, vp, view.Viewport, glm::vec2(-.5f));
                const auto delta = sprite.Transform[3] - origin;
                source[3] += delta;
                if (sprite.EntityTransform)
                    (*sprite.EntityTransform)[3] += delta;
            }
        }
        return source;
    }

    bool ViewSprite::HardPixels() const
    {
        return !Pending && Color.a > 0 && (!Texture || Texture->GetSampling().Mag == RenderHardware::Filter::Nearest);
    }

    static bool HasBillboard(const Vfx::EmitterInstance& emitter)
    {
        const auto& renderers = emitter.Compiled->Settings.Renderers;
        return std::any_of(renderers.begin(), renderers.end(), [](const auto& renderer) {
            return renderer.Kind == Vfx::RendererKind::Sprite;
        });
    }

    static bool HasBillboards(const RenderWorld& world, const RenderView& view, const std::unordered_set<UUID>& hidden)
    {
        const auto* effects = world.GetVfxWorld();
        if (!effects)
            return false;
        for (const auto& [id, instance] : effects->Instances())
        {
            if (hidden.count(id) || view.HidesPart(id, SortPart::Particle))
                continue;
            for (const auto& emitter : instance->Emitters())
            {
                // Draw lists are built before GPU simulation uploads this frame's spawns.
                if (!emitter.HiddenByDistance && emitter.Failure.empty() && Vfx::GpuEmitter::HasDrawWork(emitter) &&
                    HasBillboard(emitter))
                    return true;
            }
        }
        return false;
    }

    // Decide before pixel filtering so colour and picking agree even across separate groups.
    template<class Resolve>
    static bool SortSpriteCutouts(const std::vector<ViewSprite>& sprites, bool sorted, bool billboards, Resolve resolve)
    {
        if (!sorted || (sprites.size() < 2 && !billboards))
            return false;
        return std::any_of(sprites.begin(), sprites.end(), [&](const ViewSprite& sprite) {
            if (sprite.Facing.ShadowOnly || !sprite.Material.IsValid())
                return false;
            const auto* bindings = resolve(sprite);
            return bindings && !IsTransparentMaterial(bindings->Render.AlphaMode);
        });
    }

    static glm::vec3 SpriteSortPoint(const ViewSprite& sprite, const ViewSorting& sorting)
    {
        if (!sorting.Get({sprite.EntityID, sprite.Part}).Centre)
            return glm::vec3(sprite.EntityTransform.value_or(sprite.Transform)[3]);
        if (sprite.Deformation)
            return sprite.Deformation->ConservativeBounds().Transformed(sprite.Transform).Center();
        return glm::vec3(sprite.Transform[3]);
    }

    static void PrepareSpriteSurfaces(RenderView&                               view,
                                      bool&                                     complete,
                                      std::vector<ViewShaderDraw>&              pixels,
                                      std::unordered_set<const SpriteSurface*>& sharp,
                                      bool                                      mix,
                                      bool                                      billboards,
                                      const std::vector<glm::mat4>&             placed)
    {
        if (!view.Assets)
            return;
        using PageKey = std::tuple<AssetID, AssetID, std::array<AssetID, 3>, bool, bool>;
        std::map<PageKey, AssetID> pages;
        auto                       previous = pages.end();
        const auto                 pageFor  = [&](const ViewSprite& sprite) {
            const bool    plain = !sprite.Material.IsValid();
            const auto    maps  = sprite.PlaneSlot ? sprite.Maps : std::array<AssetID, 3> {};
            const PageKey key {sprite.Material, sprite.TextureAsset, maps, sprite.Glow, sprite.Part == SortPart::Tile};
            if (previous != pages.end() && previous->first == key)
                return previous->second;
            auto [page, inserted] = pages.try_emplace(key);
            previous = page;
            if (inserted)
            {
                auto resources = SpriteBindings(view,
                                                *view.Assets,
                                                plain ? SpriteUnlitMaterialID() : sprite.Material,
                                                sprite.TextureAsset,
                                                complete,
                                                plain,
                                                maps,
                                                sprite.Glow,
                                                sprite.Part == SortPart::Tile);
                if (resources.Bindings)
                {
                    // View-local material identity in the reserved engine namespace.
                    uint64_t slot = UINT64_MAX - pages.size();
                    while (view.MaterialResources.count({StandardShaderID().GetSourceID(), slot}))
                        --slot;
                    page->second = {StandardShaderID().GetSourceID(), slot};
                    view.MaterialResources.emplace(page->second, std::move(resources));
                }
            }
            return page->second;
        };
        const bool sharedOrder = SortSpriteCutouts(view.Sprites, mix, billboards, [&](const ViewSprite& sprite) {
            const auto page = pageFor(sprite);
            return page.IsValid() ? view.MaterialResources.at(page).Bindings.get() : nullptr;
        });
        // Most surfaces are one quad each. Keep their addresses stable even when
        // sliced sprites append more pieces than the initial estimate.
        const auto needsSurface = [mix](const ViewSprite& sprite) {
            return sprite.Deformation || sprite.PlaneSlot || sprite.Material.IsValid() ||
                   (mix && sprite.EntityID && (sprite.TextureAsset.IsValid() || !sprite.Texture));
        };
        auto       surfaces = CreateRef<std::vector<SpriteSurface>>();
        const auto count    = std::count_if(view.Sprites.begin(), view.Sprites.end(), needsSurface);
        view.Draws.reserve(view.Draws.size() + count);
        surfaces->reserve(count);
        std::vector<size_t> kept;
        size_t              next = 0;
        for (size_t i = 0; i < view.Sprites.size(); ++i)
        {
            auto& sprite = view.Sprites[i];
            if (!kept.empty())
                kept[i] = next;
            const bool plain = !sprite.Material.IsValid();
            if (needsSurface(sprite))
            {
                const auto page   = pageFor(sprite);
                const bool masked = view.Sorting.Get({sprite.EntityID, sprite.Part}).Interaction != 0;
                if (kept.empty() && (masked || page.IsValid() || sprite.Facing.ShadowOnly))
                {
                    kept.resize(view.Sprites.size() + 1);
                    std::iota(kept.begin(), kept.end(), size_t(0));
                }
                if (masked && !page.IsValid())
                    continue;
                if (page.IsValid())
                {
                    const auto& bindings = *view.MaterialResources.at(page).Bindings;
                    bool        packed   = !sprite.Parameters || sprite.Parameters->empty();
                    uint32_t    word     = 0;
                    glm::vec4   value(0);
                    if (!packed && IsStandardShader(bindings.Shader))
                    {
                        packed = true;
                        for (const auto& param : *sprite.Parameters)
                            if (param.Resolved && param.Parameter != "BaseColor" &&
                                param.Parameter != "EmissiveColor" && param.Parameter != "EmissiveIntensity")
                                packed = false;
                    }
                    else if (!packed && bindings.Blocks.size() == 1)
                    {
                        packed = true;
                        for (const auto& param : *sprite.Parameters)
                            for (const auto& slot : bindings.ParameterSlots)
                                if (param.Resolved && param.Parameter == slot.Name &&
                                    (param.RuntimeOverride || slot.Components >= 3))
                                {
                                    const auto selected = uint32_t(slot.Offset / sizeof(float)) + 1;
                                    if (word && word != selected)
                                        packed = false;
                                    word = selected;
                                    for (uint32_t j = 0; j < slot.Components; ++j)
                                        value[j] = param.Value[j];
                                }
                    }
                    const auto sourcePose = i < placed.size() ? placed[i] : PlaceSprite(sprite, view);
                    const bool separate = view.SeparatePixelSprites && sprite.HardPixels() && !sprite.Facing.ShadowOnly;
                    auto&      destination = separate && !mix ? pixels : view.Draws;
                    uint32_t   piece       = 0;
                    SpritePieces(sprite, [&](const glm::mat4& transform, glm::vec4 rect, glm::vec2 repeat) {
                        auto& draw     = destination.emplace_back();
                        draw.Mesh      = SpriteGeometry(sprite);
                        draw.Transform = transform;
                        draw.Material  = page;
                        draw.ViewMode  = SceneViewMode::Lit;
                        draw.Stencil   = ModelStencilMode::Disabled;
                        if (sprite.Deformation)
                        {
                            draw.SkinPose       = sprite.Deformation->Pose;
                            draw.WorldBounds    = sprite.Deformation->ConservativeBounds().Transformed(transform);
                            draw.HasWorldBounds = true;
                        }
                        draw.EntityID          = sprite.EntityID;
                        draw.RenderCustomDepth = sprite.RenderCustomDepth;
                        draw.CustomStencil     = sprite.CustomStencil;
                        draw.InstanceRoot      = sprite.InstanceRoot;
                        draw.CastShadows       = !plain && sprite.CastShadows;
                        draw.ReceiveShadows    = sprite.ReceiveShadows;
                        if (surfaces->size() == surfaces->capacity())
                        {
                            surfaces = CreateRef<std::vector<SpriteSurface>>();
                            surfaces->reserve(count);
                        }
                        surfaces->push_back(SpriteSurface {
                            sprite.Color,
                            rect,
                            repeat,
                            view.UnlitSprites ||
                                (sprite.PlaneSlot ? sprite.Lighting == SpriteLighting::Plane :
                                                    plain || sprite.Material == SpriteUnlitMaterialID()),
                            piece++,
                            sprite.EntityTransform.value_or(sprite.Transform),
                            sprite.Facing,
                            sourcePose,
                            packed ? sprite.Parameters : nullptr,
                            packed ? word : 0,
                            value,
                            draw.HasWorldBounds ? draw.WorldBounds.Center() : glm::vec3(sprite.Transform[3]),
                            sprite.Part,
                            view.UnlitSprites ? 0 : sprite.PlaneSlot,
                            sprite.Glow,
                            sharedOrder});
                        draw.Sprite = Ref<const SpriteSurface>(surfaces, &surfaces->back());
                        if (!packed)
                            draw.Parameters = sprite.Parameters;
                        if (separate && mix)
                            sharp.insert(draw.Sprite.get());
                        else if (separate && draw.CastShadows)
                        {
                            auto caster                = draw;
                            auto surface               = CreateRef<SpriteSurface>(*draw.Sprite);
                            surface->Facing.ShadowOnly = true;
                            caster.Sprite              = std::move(surface);
                            view.Draws.push_back(std::move(caster));
                        }
                    });
                    continue;
                }
            }
            // A missing material must not expose a shadow-only sprite in the fallback batch.
            if (sprite.Material.IsValid() && sprite.Facing.ShadowOnly)
                continue;
            if (next != i)
                view.Sprites[next] = std::move(sprite);
            ++next;
        }
        if (kept.empty())
            return;
        kept.back() = next;
        view.Sprites.resize(next);
        for (auto& item : view.ImmediateOrder)
            if (item.Kind == ViewImmediateKind::Sprites)
            {
                if (item.Count != SIZE_MAX)
                    item.Count = kept.at(item.Index + item.Count) - kept.at(item.Index);
                item.Index = kept.at(item.Index);
            }
        view.ImmediateOrder.erase(std::remove_if(view.ImmediateOrder.begin(),
                                                 view.ImmediateOrder.end(),
                                                 [&](const auto& item) {
                                                     return item.Kind == ViewImmediateKind::Sprites &&
                                                            (!item.Count || item.Index == view.Sprites.size());
                                                 }),
                                  view.ImmediateOrder.end());
    }

    static void SortSprites(std::vector<ViewSprite>& sprites,
                            const RenderView&        view,
                            const ViewSorting&       sorting,
                            bool                     picking = false)
    {
        const bool sorted = sorting.Active() || view.HasPlaneGlow;
        auto first = sprites.begin();
        if (picking && !sorted)
            first = std::stable_partition(first, sprites.end(), [](const auto& s) { return s.Material.IsValid(); });
        std::stable_sort(first, sprites.end(), [&](auto& a, auto& b) {
            if (sorted)
            {
                const auto distance = [&](const ViewSprite& sprite) {
                    return sorting.Distance(SpriteSortPoint(sprite, sorting) - view.Scene.sceneCamera.Position);
                };
                return sorting.Before({a.EntityID, a.Part}, distance(a), {b.EntityID, b.Part}, distance(b));
            }
            if (a.SortingOrder != b.SortingOrder)
                return a.SortingOrder < b.SortingOrder;
            auto da = glm::vec3(a.Transform[3]) - view.Scene.sceneCamera.Position,
                 db = glm::vec3(b.Transform[3]) - view.Scene.sceneCamera.Position;
            return glm::dot(da, da) > glm::dot(db, db);
        });
    }

#include "Camera/CameraComposition.inl"

    RenderResult Renderer::RenderSingle(RenderWorld& world, const RenderView& input, ViewTarget& target)
    {
        KANS_PROFILE_SCOPE("Render view");
        if (target.GetDevice() != m_Device)
            throw std::invalid_argument("Renderer target belongs to another device");
#ifndef KS_DIST
        const bool profile      = m_Device->IsFrameProfilingEnabled();
        const auto previousWork = profile ? m_Device->GetFrameCounters() : RenderHardware::DeviceFrameCounters {};
        const auto previousShaderCompiles = ProfileShaderCompiles();
#endif
        const auto   totalStart = RenderClockMilliseconds();
        RenderResult result;
        auto&        statistics = result.FrameStats;
        statistics.Frame        = input.PostOnly ? target.GetFrameNumber() : target.NextFrameNumber();
        {
            KANS_PROFILE_SCOPE("Copy render view inputs");
            result.View = input;
        }
        std::vector<ViewShaderDraw> materialPixels;
        std::unordered_set<const SpriteSurface*> sharp;
        auto& view = result.View;
        if (view.ClearColour)
            view.DrawEnvironment = false;
        const auto rayCaps = m_Device->GetRayTracingCapabilities();
        if (!rayCaps.RayTracingPipeline)
        {
            static std::once_flag unsupported;
            if (Log::GetCoreLogger())
                std::call_once(unsupported, [] {
                    CORE_WARN("VK_KHR_ray_tracing_pipeline unavailable. Using raster lighting and screen-space effects.");
                });
            if (view.DebugMode == SceneViewMode::PathTraced || view.DebugMode == SceneViewMode::RayTracedShadowMask)
                view.DebugMode = SceneViewMode::Lit;
        }
        if (view.DebugMode == SceneViewMode::RayTracedInstances && !rayCaps.RayQuery)
            view.DebugMode = SceneViewMode::Lit;
        if (!view.Features)
            view.Features = &target.GetDefaultFeatures();
        if (view.Viewport == glm::uvec2(0))
            view.Viewport = target.GetSize();
        if (target.GetSize() != view.Viewport)
            target.Resize(view.Viewport);
        auto& sourceCamera = target.GetTemporalState().SourceCamera;
        if (statistics.Frame > 1 && sourceCamera != view.Scene.sceneCamera.SourceEntity)
            view.CameraCut = true;
        sourceCamera = view.Scene.sceneCamera.SourceEntity;
        if (!view.Assets && world.GetAssetManager())
            view.Assets = AcquireAssetCache(*world.GetAssetManager());
        if (view.Assets)
        {
            if (view.Assets->GetDevice() != m_Device)
                throw std::invalid_argument("Renderer asset cache belongs to another device");
            world.SetAssetManager(&view.Assets->GetAssetManager());
        }
        const auto extractStart = RenderClockMilliseconds();
        {
            KANS_PROFILE_SCOPE("Synchronize render world");
            world.Synchronize(input.UpdatePrefabs);
        }
        if (!view.PostOnly)
            PrepareReflectionProbes(world, view, statistics.ReflectionProbes);
        AssetRequestScope loadRequests(view.Assets ? &view.Assets->GetAssetManager() : nullptr, result.MissingAssets);
        const auto        hidden = world.ResolveVisibility(view);
        view.HiddenHierarchy = hidden;
        const auto texts     = view.ExtractWorld ? world.CollectTexts(hidden, &view) : view.Texts;
        if (!texts.empty())
        {
            GetTextRenderer().BeginFrame();
            for (const auto& text : texts)
                text.Layout->Get().TouchGlyphs();
            FontSystem::Default().Rasterize(16);
            // Rasterization can replace placeholders; only invalidated layouts are rebuilt.
            if (view.ExtractWorld)
                world.Synchronize(input.UpdatePrefabs);
        }
        if (view.Assets)
        {
            view.Assets->CameraBatch = view.SharedCameraWork;
            view.Assets->BeginFrame();
            view.Assets->BeginTextureStreaming(view.Quality == ScalabilityTier::Low);
            world.PrepareVideoTextures(*view.Assets);
        }
        if (!view.ExtractWorld)
            world.CollectRibbons(view, hidden);
        size_t worldDrawCount = 0;
        if (view.ExtractWorld)
        {
            KANS_PROFILE_SCOPE("Extract render view");
            world.Extract(view, world.Settings, hidden);
            if (view.Assets)
                for (auto id : view.UnresolvedMeshes)
                {
                    auto& manager = view.Assets->GetAssetManager();
                    auto  status  = manager.Request<MeshAsset>(id);
                    // The CPU mesh may have arrived after world synchronization.
                    manager.RecordLoadIssue(id, MeshAsset::GetStaticType(), status.Error);
                }
            worldDrawCount          = view.Draws.size();
            const auto spriteOffset = view.Sprites.size();
            for (auto& immediate : view.ImmediateOrder)
                if (immediate.Kind == ViewImmediateKind::Sprites)
                    immediate.Count = spriteOffset;
            view.Draws.insert(view.Draws.end(), input.Draws.begin(), input.Draws.end());
            view.Meshes.insert(view.Meshes.end(), input.Meshes.begin(), input.Meshes.end());
            view.Geometry.insert(view.Geometry.end(), input.Geometry.begin(), input.Geometry.end());
            view.Sprites.insert(view.Sprites.end(), input.Sprites.begin(), input.Sprites.end());
            if (!input.Grids.empty())
                view.Grids = input.Grids; // Per-viewport plane/origin overrides the world default.
            for (auto immediate : input.ImmediateOrder)
            {
                if (immediate.Kind == ViewImmediateKind::Sprites)
                {
                    if (immediate.Count == SIZE_MAX)
                        immediate.Count = input.Sprites.size() - immediate.Index;
                    immediate.Index += spriteOffset;
                }
                view.ImmediateOrder.push_back(immediate);
            }
        }
        if (!input.PlaneData || view.ExtractWorld)
            view.Sorting = world.CollectSorting(view);
        auto layerColour = [&](UUID id) {
            auto hash =
                (view.SortingColours ? uint32_t(view.Sorting.Get(id).Layer + 1) : world.LayersOf(id)) * 2654435761u;
            hash ^= hash >> 16;
            return glm::vec3(float(hash & 255u), float((hash >> 8) & 255u), float((hash >> 16) & 255u)) / 255.f;
        };
        if (view.LayerColours)
        {
            for (auto& text : view.Texts)
                text.Style.Color = glm::vec4(layerColour(text.EntityID), text.Style.Color.a);
            for (auto& sprite : view.Sprites)
                sprite.Color =
                    glm::vec4(layerColour(sprite.LayerOwner ? sprite.LayerOwner : sprite.EntityID), sprite.Color.a);
        }
        if (view.Picture.SnapText)
        {
            const auto& eye = view.Scene.sceneCamera;
            const auto  vp  = eye.camera.GetProjectionMatrix() * eye.viewMatrix;
            for (auto& text : view.Texts)
                SnapToPicture(text.Transform, vp, view.Viewport, {});
        }
        // A project font can become ready during extraction. Upload the atlases used by the actual draws.
        if (!view.Texts.empty())
        {
            GetTextRenderer().Upload(view.Texts);
            for (const auto& text : view.Texts)
                for (const auto& glyph : text.Layout->Get().Glyphs)
                    result.Complete &=
                        glyph.Ready || glyph.Position.x == glyph.Position.z || glyph.Position.y == glyph.Position.w;
        }
        statistics.WorldSyncExtractMilliseconds = RenderClockMilliseconds() - extractStart;
        statistics.ProxiesCreated               = world.GetStats().Created;
        statistics.ProxiesUpdated               = world.GetStats().Updated;
        statistics.ProxiesRemoved               = world.GetStats().Removed;
        StartupEvents::Poll();
        const auto spriteStart = RenderClockMilliseconds();
        {
            KANS_PROFILE_SCOPE("Prepare render view UI and sprites");
            if (view.ExtractWorld && view.ExtractWorldUI)
            {
                auto uis = world.CollectUIs(view.Scene.sceneCamera, view.HiddenHierarchy);
                if (view.HiddenParts)
                    uis.erase(std::remove_if(uis.begin(),
                                             uis.end(),
                                             [&](const ViewUI& ui) {
                                                 return !ui.Screen && view.HidesPart(ui.EntityID, SortPart::UI);
                                             }),
                              uis.end());
                view.UIs.insert(view.UIs.end(), uis.begin(), uis.end());
            }
            if (view.LayerColours)
                for (auto& ui : view.UIs)
                    ui.LayerColour = layerColour(ui.EntityID);
            if (view.DeferScreen || view.PostOnly)
                view.UIs.erase(std::remove_if(view.UIs.begin(),
                                              view.UIs.end(),
                                              [&](const ViewUI& ui) { return ui.Screen == view.DeferScreen; }),
                               view.UIs.end());
            std::stable_sort(view.UIs.begin(), view.UIs.end(), [](auto& a, auto& b) {
                return a.StackRank != b.StackRank ? a.StackRank < b.StackRank : a.SortOrder < b.SortOrder;
            });
            if (!view.UIs.empty())
            {
                if (texts.empty())
                    GetTextRenderer().BeginFrame();
                result.Complete &=
                    GetUIRenderer().Prepare(view.UIs, view.Assets.get(), view.Viewport, nullptr, view.Time);
            }
            for (auto& mask : view.SpriteMasks)
            {
                auto& sprite = mask.Sprite;
                PlaceSprite(sprite, view);
                result.Complete &= !sprite.Pending;
                if (sprite.TextureAsset.IsValid() && view.Assets)
                {
                    auto status = view.Assets->GetAssetManager().Request<TextureAsset>(sprite.TextureAsset);
                    result.Complete &= status.State != AssetLoadState::Loading;
                    sprite.Texture = view.Assets->GetTexture(sprite.TextureAsset);
                }
            }
            std::vector<glm::mat4> placed;
            if (!view.Lights2D.empty() && !view.Casters2D.empty())
            {
                // Use exactly the same billboard orientation and snapped transform for the outline and draw.
                placed.reserve(view.Sprites.size());
                for (auto& sprite : view.Sprites)
                    placed.push_back(PlaceSprite(sprite, view));
            }
            if (!view.PlaneData && view.Assets &&
                (!view.Lights2D.empty() || !view.ParticleReceivers.empty() ||
                 std::any_of(view.Sprites.begin(),
                             view.Sprites.end(),
                             [](const auto& sprite) { return sprite.Lighting != SpriteLighting::Material; }) ||
                 std::any_of(view.Texts.begin(), view.Texts.end(), [](const auto& text) {
                     return text.Style.Lighting != SpriteLighting::Material;
                 })))
                PreparePlaneLighting(view, result.Complete, target.m_PlaneLighting);
            else
                target.m_PlaneLighting.reset();
            bool surfaces = false, skinnedSprites = false;
            std::map<std::pair<AssetID, bool>, Ref<Texture2D>> sheets;
            for (auto& sprite : view.Sprites)
            {
                // Glow may have activated sorting during lighting preparation.
                if (view.Sorting.Active() && sprite.LayerOwner)
                    sprite.EntityID = sprite.LayerOwner;
                if (placed.empty() && !sprite.Deformation && !sprite.PlaneSlot && !sprite.Material.IsValid() &&
                    !(view.Sorting.Active() && sprite.EntityID))
                    PlaceSprite(sprite, view);
                surfaces |= sprite.Material.IsValid() || sprite.PlaneSlot;
                skinnedSprites |= bool(sprite.Deformation);
                result.Complete &= !sprite.Pending;
                if (sprite.TextureAsset.IsValid() && view.Assets)
                {
                    const bool tile  = sprite.Part == SortPart::Tile;
                    auto&      sheet = sheets[{sprite.TextureAsset, tile}];
                    if (!sheet)
                    {
                        const auto status = view.Assets->GetAssetManager().Request<TextureAsset>(sprite.TextureAsset);
                        result.Complete &= status.State != AssetLoadState::Loading;
                        sheet = view.Assets->GetTexture(sprite.TextureAsset);
                        if (tile && sheet)
                        {
                            auto sampling   = sheet->GetSampling();
                            sampling.MaxLod = 0;
                            sampling.U = sampling.V = RenderHardware::AddressMode::ClampToEdge;
                            sheet = CreateRef<Texture2D>(sheet->GetDevice(), sheet->GetResource(), sampling);
                        }
                    }
                    sprite.Texture = sheet;
                }
            }
            const bool mix = view.Sorting.Active();
            if (skinnedSprites && mix && placed.empty())
                BatchSpriteFigures(view);
            if (surfaces || mix || skinnedSprites)
                PrepareSpriteSurfaces(view,
                                      result.Complete,
                                      materialPixels,
                                      sharp,
                                      mix,
                                      mix && HasBillboards(world, view, hidden),
                                      placed);
            // SortingOrder precedes back-to-front distance; equal distances retain submission order.
            SortSprites(view.Sprites, view, view.Sorting);
        }
        const auto buildStart = RenderClockMilliseconds();
        statistics.SpritePreparationMilliseconds = buildStart - spriteStart;
        {
            KANS_PROFILE_SCOPE("Prepare render view environment");
            const bool sceneEnvironment = view.UseWorldEnvironment && world.Environment.has_value();
            if (view.UseWorldEnvironment)
                view.Environment = world.Environment.value_or(EnvironmentSettings {});
            world.ResolveVolumes(view);
            if (view.LightweightCapture)
                view.Environment.Reflections.Method = ReflectionMethod::None;
            const auto path = view.EnvironmentPath.value_or(
                sceneEnvironment ? (world.Environment->Map.empty() ? std::filesystem::path {} :
                                                                     world.EnvironmentRoot / world.Environment->Map) :
                view.UseWorldEnvironment ? world.EnvironmentPath :
                                           std::filesystem::path {});
            // A scene that explicitly disables the map also suppresses caller-submitted skyboxes.
            if (sceneEnvironment && path.empty())
                view.Environment.ShowSkybox = false;
            const bool reuseEnvironment = !path.empty() && view.EnvironmentMaps.IrradianceMap &&
                                          !view.EnvironmentMaps.Source.empty() &&
                                          std::filesystem::absolute(path).lexically_normal() ==
                                              std::filesystem::absolute(view.EnvironmentMaps.Source).lexically_normal();
            const bool knownWorldMap =
                view.UseWorldEnvironment && !path.empty() && !view.EnvironmentMaps.Source.empty();
            if ((sceneEnvironment || view.EnvironmentPath.has_value() || knownWorldMap) && !reuseEnvironment)
            {
                // An explicit empty map or failed replacement must not reuse the previous scene's maps.
                view.EnvironmentMaps = {};
                view.BrdfLUT.reset();
            }
            if (!path.empty() && !reuseEnvironment &&
                (sceneEnvironment || view.EnvironmentPath.has_value() || !view.EnvironmentMaps.IrradianceMap))
            {
                if (auto environment = PrepareEnvironment(path))
                {
                    view.EnvironmentMaps = {environment->Maps.IrradianceMap, environment->Maps.RadianceMap, path, environment->Skybox, environment->ProbeSky};
                    view.BrdfLUT         = environment->BrdfLUT;
                }
            }
            const auto& sky = view.EnvironmentMaps.Skybox ? view.EnvironmentMaps.Skybox :
                              view.EnvironmentMaps.RadianceMap ? view.EnvironmentMaps.RadianceMap :
                                                                 view.EnvironmentMaps.IrradianceMap;
            if (view.DrawEnvironment && view.Environment.ShowSkybox && sky)
            {
                view.ImmediateOrder.push_back({ViewImmediateKind::Skybox, view.Skyboxes.size()});
                view.Skyboxes.push_back({sky, {}});
            }
        }
        if (view.CapturingProbe)
        {
            view.Environment.ScreenSpaceReflections.Enabled = false;
            view.Environment.Reflections.Method = ReflectionMethod::None;
            view.Scene.PostProcess = {};
            view.Exposure = 1.f;
        }
        const auto& meshLod = KansFileSystem::GetProjectMeshLodSettings();
        if (!view.ClusterCulling)
            view.ClusterCulling = meshLod.ClusterCulling;
        if (!view.ClusterThreshold)
            view.ClusterThreshold = meshLod.ClusterThreshold;
        view.MeshLodBias += meshLod.Bias;
        view.ShadowLodBias += meshLod.ShadowBias - 1;
        view.ApplyScalability();
        RenderFrame frame {world, view, target, *this, result.Stats, result.SpriteStats, result.Complete};
        auto        pipeline = RenderPipelineRegistry::Create(view.Pipeline);
        std::optional<RenderView>    sceneView;
        std::unique_ptr<RenderFrame> sceneFrame;
        RenderFrame*                 rendering = &frame;
        {
            StartupEvents::Poll();
            KANS_PROFILE_SCOPE("Prepare render view targets");
            const bool reference = view.DebugMode == SceneViewMode::PathTraced;
            if (!reference)
                target.ResetPathHistory();
            const auto requestedAA = reference ? AntiAliasing::None : view.AntiAliasing.value_or(view.Scene.sceneCamera.camera.GetAntiAliasing());
            uint32_t   supportedAA = 15;
            for (const auto& color : target.GetColors())
                supportedAA &= m_Device->GetSupportedSampleCounts(color->GetDesc());
            supportedAA &= m_Device->GetSupportedSampleCounts(target.GetHDR()->GetDesc());
            supportedAA &= m_Device->GetSupportedSampleCounts(target.GetDepth()->GetDesc());
            if (AntiAliasingSamples(requestedAA) > 1 && !m_Device->SupportsSampleRateShading())
                supportedAA = 1;
            view.EffectiveAA = EffectiveAntiAliasing(requestedAA, supportedAA);
            // FSR3 reconstructs perspective depth. Resolve parallel projections at native size.
            if (view.EffectiveAA == AntiAliasing::TAA &&
                (view.Scene.sceneCamera.camera.GetProjectionMatrix()[2][3] == 0.f ||
                 (!target.GetFsr3Upscaler() && !Fsr3Upscaler::Supported(*m_Device))))
            {
                view.EffectiveAA    = AntiAliasing::FXAA;
                view.TemporalJitter = false;
            }
            frame.Samples    = AntiAliasingSamples(view.EffectiveAA);
            // Upscaling is meaningful only for TAA; every other AA mode ignores this camera/view setting.
            float ratio = view.EffectiveAA == AntiAliasing::TAA ?
                              view.Upscaling.value_or(view.Scene.sceneCamera.camera.GetUpscaling()).Ratio() :
                              1.f;
            if (view.EffectiveAA == AntiAliasing::TAA && view.DynamicResolution.TargetMilliseconds > 0)
            {
                const auto& gpu   = target.GetFrameProfiler().Latest();
                const auto  scale = target.GetDynamicResolution().Update(view.DynamicResolution,
                                                                         1.f / ratio,
                                                                         gpu ? gpu->SourceFrame : 0,
                                                                         gpu ? gpu->FrameMilliseconds.value_or(0) : 0);
                ratio             = 1.f / scale;
            }
            else
                target.GetDynamicResolution().Reset();
            const auto  renderSize = UpscalingRenderSize(view.Viewport, ratio);
            auto&       sceneTarget = target.ConfigureRenderTarget(renderSize, ratio);
            if (&sceneTarget != &target)
            {
                if (view.PreserveCameraDepth)
                    ComposeCamera(target, sceneTarget.GetColors().front(), sceneTarget.GetDepth(),
                                  {0, 0, renderSize.x, renderSize.y}, CameraClear::Colour);
                sceneView                = view;
                sceneView->Viewport      = renderSize;
                sceneFrame               = std::make_unique<RenderFrame>(RenderFrame {
                    world, *sceneView, sceneTarget, *this, result.Stats, result.SpriteStats, result.Complete});
                sceneFrame->DisplayFrame = &frame;
                frame.RenderSource       = sceneFrame.get();
                // A one-pixel-wide display can still upscale vertically; the SDK's extra -1 applies there too.
                sceneFrame->MaterialMipBias =
                    renderSize.x == view.Viewport.x ? -1.f : UpscalingMipBias(renderSize.x, view.Viewport.x);
                sceneTarget.NextFrameNumber();
                rendering = sceneFrame.get();
            }
            statistics.RenderSize  = renderSize;
            statistics.DisplaySize = view.Viewport;
            if (!reference && view.EffectiveAA != AntiAliasing::TAA && target.GetFsr3Upscaler())
            {
                target.ReleaseFsr3Upscaler();
                // The general pool intentionally retains allocations on empty graphs. An AA-mode
                // transition must also release the FSR scratch images it cached for this view.
                target.GetTransientPool() = {};
            }
            statistics.EffectiveAA      = view.EffectiveAA;
            statistics.EffectiveSamples = frame.Samples;
            if (frame.Samples == 1)
                target.GetTransientPool().DiscardMultisampled();
        }
        {
            KANS_PROFILE_SCOPE("Begin render device frame");
            m_Device->BeginFrame();
        }
        double                        executeStart = 0;
        std::shared_ptr<GraphCapture> capture;
        try
        {
            {
                KANS_PROFILE_SCOPE("Prepare view exposure");
                view.GPUExposure    = {};
                const auto exposure = view.GetPostProcessSettings().Exposure;
                if (exposure.Mode == ExposureMode::Automatic)
                {
                    auto previous = target.GetAutoExposure();
                    if (!previous || previous->NeedsReset(world.GetIdentity(), view.CameraCut))
                    {
                        target.InvalidateTemporalHistory();
                        target.GetAutoExposure() = previous;
                    }
                    auto& automatic = target.GetAutoExposure();
                    if (!automatic)
                        automatic = std::make_shared<AutoExposurePass>();
                    automatic->Prepare(
                        *m_Device,
                        world.GetIdentity(),
                        view.CameraCut,
                        std::clamp(exposure.ManualEV100, exposure.Automatic.MinEV, exposure.Automatic.MaxEV),
                        exposure.Compensation);
                    view.GPUExposure            = automatic->Input();
                    result.Stats.AutoExposureEV = automatic->CurrentEV();
                }
                else
                    target.GetAutoExposure().reset();
                if (sceneView)
                    sceneView->GPUExposure = view.GPUExposure;
            }
            {
                StartupEvents::Poll();
                KANS_PROFILE_SCOPE("Prepare view pipeline and features");
                const auto* gpuCulling    = std::getenv("KANS_GPU_MESH_CULLING");
                const auto  cullingSwitch = gpuCulling ? std::string_view(gpuCulling) : std::string_view();
                const bool  useGpuCulling =
                    view.GpuCulling.value_or(cullingSwitch == "1" || view.ClusterCulling == ClusterMode::On ||
                                             rendering->View.Draws.size() >= 128);
                if (useGpuCulling && !view.LayerLights && !view.LayerColours && view.Pipeline == "Forward" &&
                    frame.Samples == 1 && cullingSwitch != "0" && m_Device->GetIndirectCapabilities().DrawCount)
                {
                    auto& storage = rendering->Output.GetGpuMeshCulling();
                    if (!storage)
                        storage = std::make_shared<GpuMeshCulling>();
                    rendering->GpuCulling = storage.get();
                    storage->Begin(statistics.Frame);
                }
                {
                    KANS_PROFILE_SCOPE("Prepare static batches");
                    rendering->PrepareMeshLods();
                    statistics.StaticBatches = rendering->PrepareStaticBatches(worldDrawCount);
                }
                {
                    KANS_PROFILE_SCOPE("Prepare particles");
                    ParticleRenderFeature particles;
                    particles.Prepare(rendering->View, *rendering);
                }
                if (view.Features)
                {
                    KANS_PROFILE_SCOPE("Prepare view render features");
                    view.Features->Prepare(rendering->View, *rendering);
                }
                if (rendering->View.DebugMode == SceneViewMode::RayTracedShadowMask)
                    for (auto& draw : rendering->View.Draws)
                        draw.ViewMode = SceneViewMode::Lit;
                rendering->PrepareDrawLists();
                {
                    StartupEvents::Poll();
                    KANS_PROFILE_SCOPE("Prepare render pipeline");
                    auto& prepared = rendering->View;
                    pipeline->Prepare(prepared);
                    if (!sharp.empty())
                    {
                        // Only a final run can move to the nearest-sampled layer. Earlier
                        // pictures must blend underneath later world draws at picture size.
                        const auto* effects = world.GetVfxWorld();
                        for (auto it = prepared.MaterialOrder.rbegin(); it != prepared.MaterialOrder.rend(); ++it)
                        {
                            if (it->UI || it->Text)
                                break;
                            auto& draw = prepared.Draws[it->DrawIndex];
                            if (!sharp.count(draw.Sprite.get()))
                                break;
                            const auto owner   = prepared.SortingOwner(*it);
                            bool       covered = false;
                            if (effects)
                                for (const auto& [id, instance] : effects->Instances())
                                {
                                    if (hidden.count(id) || view.HidesPart(id, SortPart::Particle))
                                        continue;
                                    for (const auto& emitter : instance->Emitters())
                                    {
                                        const auto bounds = instance->ParticleBounds(emitter);
                                        const auto centre = bounds.IsValid() ? bounds.Center() :
                                                                               glm::vec3(instance->OwnerTransform()[3]);
                                        covered |= prepared.Sorting.Before(
                                            owner,
                                            it->DistanceSquared,
                                            {id, SortPart::Particle},
                                            prepared.Sorting.Distance(centre - prepared.Scene.sceneCamera.Position));
                                    }
                                }
                            if (covered)
                                break;
                            materialPixels.push_back(draw);
                            if (draw.CastShadows)
                            {
                                auto caster               = CreateRef<SpriteSurface>(*draw.Sprite);
                                caster->Facing.ShadowOnly = true;
                                draw.Sprite               = std::move(caster);
                            }
                            else
                                draw.Ready = false;
                        }
                        if (!materialPixels.empty())
                        {
                            std::reverse(materialPixels.begin(), materialPixels.end());
                            pipeline->Prepare(prepared);
                        }
                    }
                    // Resolve the effective environment and visible material receivers before allocating GI.
                    if (view.DebugMode != SceneViewMode::PathTraced)
                        PrepareIrradianceVolumes(*rendering, target, statistics.IrradianceVolumes);
                    if (sceneView)
                    {
                        view          = *sceneView;
                        view.Viewport = target.GetSize();
                        pipeline->Prepare(view);
                    }
                }
                const bool realtime = view.DebugMode != SceneViewMode::PathTraced;
                if (realtime && !view.LightweightCapture && !view.LayerLights && view.ShadowOnly.empty())
                    rendering->SelectRayShadows();

                rendering->TraceReflections =
                    realtime && !view.LightweightCapture && rendering->Samples == 1 && rendering->View.Assets &&
                    rendering->View.Environment.Reflections.Method == ReflectionMethod::RayTraced &&
                    RayTracingScene::Available(*m_Device, world);
                // Only Standard opaque/masked draws can populate the receiver surface. In
                // particular, don't force particle-only and custom LDR views through HDR.
                if (rendering->TraceReflections)
                {
                    const auto& order = rendering->View.MaterialOrder;
                    rendering->TraceReflections = std::any_of(order.begin(), order.end(), [&](const auto& item) {
                        if (item.Text || item.UI || IsTransparentMaterial(item.Render.AlphaMode))
                            return false;
                        const auto& draw = rendering->View.Draws[item.DrawIndex];
                        if (draw.ViewMode != SceneViewMode::Lit)
                            return false; // Debug draws never bind filtered reflections in ForwardDraw.
                        auto* bindings = rendering->GetBindings(draw.Material, false);
                        return bindings && IsStandardShader(bindings->Shader);
                    });
                }
                if (realtime && !rendering->TraceReflections)
                {
                    auto& state = rendering->Output.GetTemporalState();
                    if (state.RayReflections) state.ReflectionValid = false;
                    state.RayReflections.reset();
                    state.ReflectionSource.reset();
                }
                {
                    KANS_PROFILE_SCOPE("Prepare temporal rendering");
                    if (realtime) rendering->PrepareTemporal();
                }
                if (view.Debug.CaptureGraph)
                {
                    capture = target.GetGraphCapture();
                    capture->BeginFrame(view.Debug,
                                        statistics.Frame,
                                        DeviceProjection(view.Scene.sceneCamera.camera.GetProjectionMatrix(),
                                                         m_Device->GetCoordinateConventions()));
                }
            }
            StartupEvents::Poll();
            result.Graph.SetExecutionDebug(&target.GetFrameProfiler(), statistics.Frame, capture.get());
            auto& graphCache = target.GetGraphCompileCache();
            result.Graph.ReserveDeclarations(graphCache);
            {
                KANS_PROFILE_SCOPE("Declare frame graph");
                if (!RayTracingScene::Declare(result.Graph, world, view, target, m_Device, statistics.RayTracing))
                {
                    pipeline->Build(result.Graph, *rendering);
                    statistics.DynamicGI = rendering->DynamicGI;
                    statistics.Reflections = rendering->ReflectionStats;
                    rendering->DisplayRayShadows(result.Graph);
                }
            }
            statistics.DrawPreparation = rendering->DrawPreparation;
            // Graphs are per view. Shared material textures render once before this graph's views sample them.
            if (view.Assets)
            {
                KANS_PROFILE_SCOPE("Update material render textures");
                const auto* application = Application::TryGet();
                const auto  token       = view.RenderTextureFrame.value_or(
                    application ? application->GetFrameNumber() : uint64_t(std::hash<float> {}(view.Time)));
                // A material preview can have a static view clock. Runtime textures share the application's
                // clock across previews and scene cameras; headless callers provide their own frame time.
                const double textureTime = application ? application->GetTime() : view.Time;
                result.Complete &=
                    view.Assets->UpdateRenderTextures(*this, token, textureTime, view.MaterialParameters);
            }
            statistics.GraphBuildMilliseconds = RenderClockMilliseconds() - buildStart;
            const auto compileStart           = RenderClockMilliseconds();
            result.Graph.Compile(&graphCache);
            statistics.CompileMilliseconds = RenderClockMilliseconds() - compileStart;
            statistics.RecordedBeforeExecuteMilliseconds = result.Graph.PassRecordMilliseconds();
            executeStart                   = RenderClockMilliseconds();
            StartupEvents::Poll();
            result.Graph.Execute(*m_Device, target.GetTransientPool());
            if (view.SeparatePixelSprites && !view.PostOnly)
            {
                // Draw nearest-sampled sprite coverage once, against the resolved room depth.
                // Keeping it out of the temporal history also avoids trails behind moving figures.
                auto& layer  = target.m_PixelSprites;
                bool  active = false, erasing = false;
                for (const auto& run : view.ImmediateOrder)
                    if (run.Kind == ViewImmediateKind::Sprites)
                    {
                        const auto end = run.Count == SIZE_MAX ? view.Sprites.size() : run.Index + run.Count;
                        for (size_t i = run.Index; i < end; ++i)
                        {
                            const auto& sprite = view.Sprites.at(i);
                            const bool  erase  = !sprite.HardPixels();
                            if (erase && !active)
                                continue;
                            // A later filtered sprite already contributes to the room.
                            // Remove just its coverage from the earlier sharp layer.
                            if (active && erase != erasing)
                            {
                                auto& sprites = GetSpriteBatch();
                                sprites.EndScene();
                                const auto& eye = view.Scene.sceneCamera;
                                sprites.BeginScene(eye.camera,
                                                   eye.viewMatrix,
                                                   {true, false, RenderHardware::CompareOp::LessEqual, 15, erase});
                                erasing = erase;
                            }
                            if (!active)
                            {
                                if (!layer)
                                    layer = std::make_shared<ViewTarget>(m_Device, 1);
                                layer->Resize(view.Viewport);
                                auto output                      = layer->Target(RenderHardware::LoadOp::Clear);
                                output.Colors.front().ClearColor = {0, 0, 0, 0};
                                auto clear                       = m_Device->CreateCommandList();
                                clear->BeginRendering(output);
                                clear->EndRendering();
                                m_Device->Submit(clear);
                                output.Depth.Target = target.GetDepth();
                                auto& sprites       = GetSpriteBatch();
                                sprites.SetTarget(m_Device, output);
                                const auto& eye = view.Scene.sceneCamera;
                                sprites.BeginScene(eye.camera, eye.viewMatrix, {true, false});
                                active = true;
                            }
                            GetSpriteBatch().DrawSprite(sprite);
                        }
                    }
                if (active)
                {
                    GetSpriteBatch().EndScene();
                    GetSpriteBatch().ClearTarget();
                }
                else
                    layer.reset();
            }
            if (rendering->PendingPathSamples)
                target.PathSamples = *rendering->PendingPathSamples;
            if (statistics.RayTracing.TlasBytes)
            {
                statistics.RayTracing = world.RayTracing->Statistics();
                statistics.RayTracing.ScratchBytes = m_Device->GetRayTracingScratchBytes();
            }
            if (capture)
                result.Captures = capture->Latest();
            result.Graph.ReleaseRecorders();
        }
        catch (...)
        {
            result.Graph.ReleaseRecorders();
            target.GetFrameProfiler().AbortFrame(statistics.Frame);
            target.ResetPathHistory();
            if (rendering->GpuCulling)
                rendering->GpuCulling->Invalidate();
            target.InvalidateTemporalHistory();
            if (rendering->Output.GetShadowStorage())
                rendering->Output.GetShadowStorage()->InvalidateStaticCaches();
            if (m_Sprites)
                m_Sprites->ClearTarget();
            m_Device->EndFrame();
            throw;
        }
        {
            KANS_PROFILE_SCOPE("End render device frame");
            m_Device->EndFrame();
        }
        statistics.ExecuteSubmitMilliseconds = RenderClockMilliseconds() - executeStart;
        {
            KANS_PROFILE_SCOPE("Collect render view pass statistics");
            statistics.PassRecordMilliseconds = result.Graph.PassRecordMilliseconds();
            statistics.Passes                 = result.Graph.Statistics();
            statistics.Gpu                    = target.GetFrameProfiler().Latest();
            statistics.Draws                  = RenderHardware::CommandStatistics {};
            std::unordered_map<GraphDebugID, double> gpuTimings;
            if (statistics.Gpu)
            {
                gpuTimings.reserve(statistics.Gpu->Passes.size());
                for (const auto& gpu : statistics.Gpu->Passes)
                    gpuTimings[gpu.ID] = gpu.EndMilliseconds - gpu.BeginMilliseconds;
            }
            for (auto& pass : statistics.Passes)
            {
                if (pass.Culled)
                    continue;
                if (!pass.Draws)
                    statistics.Draws.reset();
                else if (statistics.Draws)
                {
                    statistics.Draws->DrawCalls += pass.Draws->DrawCalls;
                    statistics.Draws->Triangles += pass.Draws->Triangles;
                    statistics.Draws->IndirectDraws += pass.Draws->IndirectDraws;
#ifndef KS_DIST
                for (size_t category = 0; category < statistics.DrawCategories.size(); ++category)
                    statistics.DrawCategories[category] += pass.Draws->Categories[category];
#endif
                }
                if (const auto gpu = gpuTimings.find(pass.ID); gpu != gpuTimings.end())
                    pass.GpuMilliseconds = gpu->second;
            }
        }
        if (sceneView)
        {
            view.Culling     = sceneView->Culling;
            view.ShadowStats = sceneView->ShadowStats;
            view.Shadows     = sceneView->Shadows;
        }
        statistics.Culling               = view.Culling;
        statistics.RayTracedShadows = rendering->View.RayTracedShadows;
        if (rendering->TraceShadows && world.RayTracing)
        {
            statistics.RayTracing = world.RayTracing->Statistics();
            statistics.RayTracing.ScratchBytes = m_Device->GetRayTracingScratchBytes();
        }
        statistics.Shadows               = view.ShadowStats.PerPass;
        if (auto* culling = rendering->GpuCulling)
        {
            if (rendering->CameraCullSource.Index != uint32_t(-1))
                statistics.CameraInstanceSlotsUploaded = culling->Camera.UploadedSlots();
            statistics.ShadowInstanceSlotsUploaded = culling->Shadows.UploadedSlots();
            culling->Finish(statistics, m_Device->IsFrameProfilingEnabled());
            view.Culling = statistics.Culling;
            if (statistics.GpuCulling)
                for (const auto& pass : statistics.GpuCulling->Passes)
                {
                    if (pass.Name == "Depth prepass")
                    {
                        result.Stats.PrepassDrawCalls += uint32_t(pass.Draws);
                        result.Stats.PrepassTriangles += pass.Triangles;
                    }
                    if (pass.Category == RenderHardware::DrawCategory::Opaque ||
                        pass.Category == RenderHardware::DrawCategory::Shadow)
                    {
                        result.Stats.DrawCalls += uint32_t(pass.Draws);
                        result.Stats.Triangles += pass.Triangles;
                        if (pass.Category == RenderHardware::DrawCategory::Opaque)
                            result.Stats.VisibleMeshlets += pass.VisibleMeshlets;
                        for (size_t level = 0; level < MeshLodLimit; ++level)
                            result.Stats.TrianglesByLod[level] += pass.TrianglesByLod[level];
                    }
                }
        }
        statistics.SkippedShadowLights   = view.ShadowStats.SkippedShadowLights;
        statistics.ShadowedLights = view.ShadowStats.ShadowedLights + rendering->AdditionalRayShadows;
        for (const auto& shadow : statistics.Shadows)
        {
            statistics.CachedShadowCasters += shadow.CachedCasters;
            statistics.StaticShadowCastersRendered += shadow.StaticCastersRendered;
            statistics.MovableShadowCastersRendered += shadow.MovableCastersRendered;
        }
        statistics.StaticShadowCacheBytes       = view.ShadowStats.CacheBytes;
        statistics.ShadowCacheHits              = view.ShadowStats.CacheHits;
        statistics.ShadowCacheMisses            = view.ShadowStats.CacheMisses;
        result.Complete &= result.MissingAssets.Items.empty();
        if (!result.Complete && rendering->Output.GetShadowStorage())
            rendering->Output.GetShadowStorage()->InvalidateStaticCaches();
        statistics.DirectionalLights =
            view.Scene.HasDirectionalLight || LightRadiance(view.Scene.dirLight) != glm::vec3(0) ? 1 : 0;
        statistics.PointLights           = view.Scene.pointLights.empty() ?
                                               (LightRadiance(view.Scene.pointLight) != glm::vec3(0) ? 1 : 0) :
                                               uint32_t(view.Scene.pointLights.size());
        statistics.BloomMipCount         = view.BloomMipCount;
        statistics.TransientTextureSlots = target.GetTransientPool().Size();
        const auto memory                = m_Device->GetStats();
        statistics.DeviceTextureBytes    = memory.TextureBytes;
        statistics.DeviceBufferBytes     = memory.BufferBytes;
        // Free slots not used by this view must not pin old viewport/font images
        // when a scene becomes empty. Active view and GPU leases keep their slots busy.
        for (const auto& storage : m_Uniforms)
            if (storage.use_count() == 1)
            {
                storage->Begin();
                storage->End();
            }
        result.CameraPasses = result.Graph.PassCount();
        if (statistics.Gpu)
            result.CameraGpuMilliseconds = statistics.Gpu->PassMilliseconds;
        statistics.TotalMilliseconds     = RenderClockMilliseconds() - totalStart;
        if (view.Assets)
            statistics.TextureStreaming = view.Assets->GetTextureStreamingStats();
#ifndef KS_DIST
        if (profile)
        {
            statistics.DetailedCounters = true;
            if (const auto* application = Application::TryGet())
                statistics.ApplicationFrame = application->GetFrameNumber();
            statistics.DeviceWork     = m_Device->GetFrameCounters().Since(previousWork);
            statistics.Memory         = m_Device->GetMemoryProfile();
            statistics.ShaderCompiles = ProfileShaderCompiles() - previousShaderCompiles;
            statistics.SpotLights     = uint32_t(view.Scene.spotLights.size());
            statistics.AreaLights     = uint32_t(view.Scene.areaLights.size());
            for (const auto& shadow : statistics.Shadows)
                if ((shadow.CacheUpdated && !shadow.CacheScrolled) || shadow.CacheBypassed)
                {
                    statistics.ShadowFullRedraws += shadow.CacheUpdated;
                    ++statistics.ShadowMissReasons[size_t(shadow.CacheMissReason)];
                }
            PlotFrameStatistics(statistics);
        }
#endif
        if (!materialPixels.empty())
        {
            // Keep the original material, lighting and depth test, but rasterize at the
            // picture resolution without temporal jitter or reconstruction.
            auto& layer = target.m_MaterialPixels;
            if (!layer)
                layer = std::make_shared<ViewTarget>(m_Device, 1);
            layer->Resize(view.Viewport);
            layer->m_FrameNumber          = statistics.Frame - 1;
            layer->m_PresentationProfiler = &target.GetFrameProfiler();
            ComposeCamera(target,
                          layer->GetColors().front(),
                          layer->GetDepth(),
                          {0, 0, view.Viewport.x, view.Viewport.y},
                          CameraClear::Colour,
                          true);
            RenderView pixels;
            pixels.Viewport           = view.Viewport;
            pixels.Scene              = view.Scene;
            pixels.Assets             = view.Assets;
            pixels.MaterialResources  = view.MaterialResources;
            pixels.MaterialParameters = view.MaterialParameters;
            pixels.Draws              = std::move(materialPixels);
            pixels.SpriteMasks        = view.SpriteMasks;
            pixels.PlaneData          = view.PlaneData;
            pixels.HasPlaneGlow       = view.HasPlaneGlow;
            pixels.Sorting            = view.Sorting;
            pixels.SortingColours     = view.SortingColours;
            pixels.LayerColours       = view.LayerColours;
            if (auto* effects = world.GetVfxWorld())
                for (const auto& [id, instance] : effects->Instances())
                    pixels.HiddenEntities.insert(id);
            pixels.ExtractWorld = pixels.DrawEnvironment = false;
            pixels.ReadOnlyParticles = pixels.PreserveCameraDepth = true;
            pixels.UpdatePrefabs                                  = false;
            pixels.ClearColour                                    = glm::vec4(0);
            pixels.AntiAliasing                                   = AntiAliasing::None;
            pixels.Time                                           = view.Time;
            pixels.Quality                                        = view.Quality;
            pixels.EnvironmentMaps                                = view.EnvironmentMaps;
            pixels.Environment                                    = view.Environment;
            pixels.UseWorldEnvironment                            = false;
            pixels.SkipPostEffects                                = view.SkipPostEffects;
            pixels.SharedCameraWork                               = view.SharedCameraWork;
            auto rendered                                         = RenderSingle(world, pixels, *layer);
            result.Complete &= rendered.Complete;
            result.MissingAssets.Items.insert(rendered.MissingAssets.Items.begin(), rendered.MissingAssets.Items.end());
        }
        else if (!view.PostOnly)
            target.m_MaterialPixels.reset();
        return result;
    }
    struct SpriteSelection
    {
        bool                                                         Sorted = false;
        std::shared_ptr<UniformRange>                                Frame = std::make_shared<UniformRange>();
        std::map<std::tuple<AssetID, AssetID, bool>, ViewMaterialResources> Pages;

        const ViewMaterialResources& Page(const RenderView& view, RenderAssetCache& cache, const ViewSprite& sprite)
        {
            const bool plain      = !sprite.Material.IsValid();
            auto [page, inserted] =
                Pages.try_emplace({sprite.Material, sprite.TextureAsset, sprite.Part == SortPart::Tile});
            if (inserted)
            {
                bool complete = true;
                page->second  = SpriteBindings(view,
                                              cache,
                                              plain ? SpriteUnlitMaterialID() : sprite.Material,
                                              sprite.TextureAsset,
                                              complete,
                                              plain,
                                              {},
                                              false,
                                              sprite.Part == SortPart::Tile);
            }
            return page->second;
        }
    };

    static bool AppendSpriteCoverage(Renderer&                                renderer,
                                     const RenderView&                        view,
                                     const std::shared_ptr<RenderAssetCache>& cache,
                                     const ViewSprite&                        sprite,
                                     uint32_t                                 entityIndex,
                                     SpriteSelection&                         context,
                                     std::vector<MeshDraw>&                   draws,
                                     float                                    threshold = -1)
    {
        const bool plain = !sprite.Material.IsValid();
        if (cache && sprite.EntityID != UUID::None)
        {
            const auto& page     = context.Page(view, *cache, sprite);
            auto        bindings = page.Bindings;
            if (bindings && sprite.Parameters)
            {
                auto* resolved = cache->GetInstanceMaterialBindings(*bindings, sprite.Parameters);
                if (resolved != bindings.get())
                    bindings = std::make_shared<GpuMaterialBindings>(resolved->Snapshot());
            }
            if (bindings)
            {
                const auto* shader = page.Shader ? page.Shader.get() : cache->GetShader(bindings->Shader);
                const auto* mesh   = cache->GetMesh(SpriteGeometry(sprite));
                if (!shader || !mesh || !mesh->EnsureBuffers())
                    return true;
                SpritePieces(sprite, [&](const glm::mat4& transform, glm::vec4 rect, glm::vec2 repeat) {
                    MeshDraw   draw {mesh, transform, entityIndex, 0};
                    const auto normal = SpriteSurface {sprite.Color,
                                                       rect,
                                                       repeat,
                                                       sprite.Material == SpriteUnlitMaterialID(),
                                                       0,
                                                       glm::mat4(1),
                                                       sprite.Facing}
                                            .Instance(transform);
                    if (sprite.Deformation)
                        draw.Palette = cache->GetSkinningPalette(sprite.Deformation->Pose, mesh);
                    draw.SortedBlend = context.Sorted && IsTransparentMaterial(bindings->Render.AlphaMode);
                    draw.Coverage    = [&renderer,
                                     threshold,
                                     palette = draw.Palette,
                                     sorted  = context.Sorted,
                                     plain,
                                     &view,
                                     cache,
                                     shader,
                                     mesh,
                                     transform,
                                     normal,
                                     material   = bindings,
                                     frameRange = context.Frame,
                                     program    = page.Shader](auto&                               commands,
                                                                    const auto&                         storage,
                                                                    const glm::mat4&                    projection,
                                                                    uint32_t                            id,
                                                                    const RenderHardware::PipelineDesc& target) {
                        auto& pickFrame = *frameRange;
                        if (!pickFrame.Buffer)
                        {
                            auto frame =
                                view.LightingUniforms ? *view.LightingUniforms : MakeLightingUniforms(view.Scene);
                            frame.CameraPosition       = glm::vec4(view.Scene.sceneCamera.Position, 1);
                            frame.DirectionalAmbient.w = view.Environment.SurfaceWetness;
                            frame.ViewProjection       = projection;
                            frame.Time                 = view.Time;
                            pickFrame                  = storage->Allocate(*renderer.GetDevice(), sizeof(frame));
                            pickFrame.Buffer->Write(pickFrame.Offset, &frame, sizeof(frame));
                        }
                        const auto&          state = material->Render;
                        EngineObjectUniforms object {
                            transform,
                            normal,
                               {float(state.AlphaMode), threshold >= 0 ? threshold : state.AlphaCutoff, 1, -1}};
                        // Two 16-bit halves preserve every raster ID through float transport.
                        object.NormalMatrix[2].w = float(id & 65535u);
                        object.NormalMatrix[3].z = float(id >> 16);
                        auto o                   = storage->Allocate(*renderer.GetDevice(), sizeof(object));
                        o.Buffer->Write(o.Offset, &object, sizeof(object));
                        MaterialPassData data;
                        data.Palette = palette;
                        data.PickImmediateSprite =
                            plain && !sorted && target.ColorFormats.front() == RenderHardware::Format::RGBA8Unorm;
                        data.OrderedSprite =
                            sorted && (!IsTransparentMaterial(state.AlphaMode) || !target.DepthStencil.DepthWrite);
                        data.ColorFormats = target.ColorFormats;
                        if (target.ColorFormats.front() == RenderHardware::Format::R8Unorm && target.HasDepthStencil)
                            data.SelectionDepth = target.DepthStencilFormat;
                        data.UniformStorage     = storage;
                        data.Frame              = pickFrame.Buffer;
                        data.FrameOffset        = pickFrame.Offset;
                        data.Object             = o.Buffer;
                        data.ObjectOffset       = o.Offset;
                        data.Environment        = renderer.GetMaterialEnvironment({});
                        data.EnvironmentSampler = renderer.GetMaterialEnvironmentSampler();
                        data.MaterialParameters = view.MaterialParameters;
                        RecordSpriteCoverage(*cache, commands, *shader, *material, *mesh, data);
                    };
                    draws.push_back(std::move(draw));
                });
                return true;
            }
        }

        return false;
    }

    void Renderer::AppendEntityDraws(RenderWorld&           world,
                                     const RenderView&      view,
                                     UUID                   entity,
                                     uint32_t               id,
                                     std::vector<MeshDraw>& draws)
    {
        AppendEntityDraws(world, view, std::vector<UUID> {entity}, id, draws);
    }

    void Renderer::AppendEntityDraws(RenderWorld&             world,
                                     const RenderView&        view,
                                     const std::vector<UUID>& entities,
                                     uint32_t                 id,
                                     std::vector<MeshDraw>&   draws)
    {
        auto cache = view.Assets;
        if (!cache && world.GetAssetManager())
            cache = AcquireAssetCache(*world.GetAssetManager());
        if (cache)
            world.SetAssetManager(&cache->GetAssetManager());
        world.Synchronize();
        std::unordered_set<UUID> roots(entities.begin(), entities.end());
        roots.erase(UUID::None);
        const auto selected = world.ResolveHiddenEntities(roots);
        const auto matches  = [&](UUID owner, UUID instance) { return selected.count(owner) || roots.count(instance); };
        std::vector<ViewSprite> sprites;
        SpriteSelection         context;
        world.CollectSprites(sprites, view.HiddenHierarchy, view.Assets.get(), false, nullptr, nullptr, &view);
        for (auto& sprite : sprites)
            if (!(sprite.Material.IsValid() && sprite.Facing.ShadowOnly) && sprite.EntityID != UUID::None &&
                sprite.Color.a > 0 && matches(sprite.EntityID, sprite.InstanceRoot) &&
                world.IsIsolated(view.Highlights, sprite.EntityID, sprite.InstanceRoot, 0))
            {
                PlaceSprite(sprite, view);
                if (AppendSpriteCoverage(*this, view, cache, sprite, id, context, draws))
                    continue;
                MeshDraw draw {&GetTextRenderer().BoundsQuad(),
                               glm::translate(sprite.Transform, glm::vec3(-0.5f, -0.5f, 0)),
                               id,
                               0};
                draw.DoubleSided = true;
                draws.push_back(draw);
            }
        for (const auto& text : world.CollectTexts(view.HiddenHierarchy, &view))
            if (!text.Style.Text.empty() && view.Highlights.Isolate.empty() &&
                matches(text.EntityID, text.InstanceRoot))
                draws.push_back(GetTextRenderer().BoundsDraw(text, view.Scene.sceneCamera, id));
        const bool single = entities.size() == 1;
        for (const auto& proxy : world.CollectDraws(single ? entities.front() : UUID(UUID::None), view.HiddenHierarchy))
        {
            if ((!single && !matches(proxy.EntityID, proxy.InstanceRoot)) ||
                view.HidesPart(proxy.EntityID, SortPart::Mesh))
                continue;
            const auto  resource = view.MeshResources.find(proxy.Mesh);
            const auto* mesh     = resource != view.MeshResources.end() ? resource->second.get() :
                                   cache                                ? cache->GetMesh(proxy.Mesh, false) :
                                                                          nullptr;
            if (mesh && proxy.Section < mesh->Sections.size() &&
                world.IsIsolated(
                    view.Highlights, proxy.EntityID, proxy.InstanceRoot, mesh->Sections[proxy.Section].MaterialSlot))
            {
                if (!mesh->EnsureBuffers())
                    continue;
                draws.push_back({mesh,
                                 proxy.Transform,
                                 id,
                                 proxy.Section,
                                 cache ? cache->GetSkinningPalette(proxy.SkinPose, mesh) :
                                         RenderHardware::Handle<RenderHardware::Buffer>()});
            }
        }
    }
#ifndef KANS_COOKED_PLAYER
    // Picking uses the editor selection shaders, which are absent from a cooked game.
    ScenePickHit Renderer::PickSceneSurface(RenderWorld&               world,
                                            const RenderView&          view,
                                            glm::uvec2                 pixel,
                                            PickMode                   mode,
                                            std::vector<ScenePickHit>* stack)
    {
        if (stack)
            stack->clear();
        auto cache = view.Assets;
        if (!cache && world.GetAssetManager())
            cache = AcquireAssetCache(*world.GetAssetManager());
        if (cache)
            world.SetAssetManager(&cache->GetAssetManager());
        world.Synchronize();
        RenderView visibility;
        visibility.HiddenEntities                 = view.HiddenEntities;
        visibility.RenderLayers                   = view.RenderLayers;
        visibility.ShowOnly                       = view.ShowOnly;
        visibility.HiddenParts = view.HiddenParts;
        visibility.Scene.sceneCamera.SourceEntity = view.Scene.sceneCamera.SourceEntity;
        const auto               hidden           = world.ResolveVisibility(visibility);
        auto                     sorting          = world.CollectSorting(view);
        struct CoveredSurface
        {
            ViewSprite Sprite;
            uint32_t   Depth     = 0;
            bool       Billboard = false;
        };
        std::vector<CoveredSurface> coveredSurfaces;
        std::unordered_set<UUID>    topPanels;
        if (view.Highlights.Isolate.empty() && pixel.x < view.Viewport.x && pixel.y < view.Viewport.y)
        {
            // Sample the actual UI and particle shaders around the pointer, including transparent holes.
            const auto&                 eye        = view.Scene.sceneCamera;
            std::unique_ptr<ViewTarget> target;
            std::vector<uint8_t>        empty;
            const auto sample = [&](UUID owner, const ViewUI* ui, ParticlePickSample* particle, uint32_t& depth) {
                RenderView probe;
                probe.ParticlePick      = particle;
                probe.Picture.SnapParticles = view.Picture.SnapParticles;
                probe.Assets            = cache;
                probe.MaterialResources = view.MaterialResources;
                probe.MeshResources     = view.MeshResources;
                probe.Scene.sceneCamera = eye;
                probe.AntiAliasing      = AntiAliasing::None;
                probe.ExtractWorld = probe.UseWorldEnvironment = probe.DrawEnvironment = false;
                probe.ClearColour                                                      = glm::vec4(0);
                probe.ShowOnly.emplace();
                if (ui)
                    probe.UIs.push_back(*ui);
                else if (owner)
                    probe.ShowOnly->insert(owner);
                probe.Viewport         = {8, 8};
                const glm::vec2 scale  = glm::vec2(view.Viewport) / 8.f;
                const glm::vec2 offset = scale - glm::vec2(pixel) / 4.f;
                auto            crop =
                    glm::translate(glm::mat4(1), glm::vec3(offset, 0)) * glm::scale(glm::mat4(1), glm::vec3(scale, 1));
                probe.Scene.sceneCamera.camera.SetProjectionMatirx(crop * eye.camera.GetProjectionMatrix());
                Render(world, probe, *target);
                using namespace RenderHardware;
                const auto row      = DeviceRow(4, 8, m_Device->GetCoordinateConventions());
                auto       buffer   = m_Device->CreateBuffer({16, BufferUsage::CopyDestination, MemoryUsage::Readback});
                auto       commands = m_Device->CreateCommandList();
                commands->CopyTextureTexelToBuffer(target->GetColors()[0], {}, 4, row, buffer);
                if (particle)
                    commands->CopyTextureTexelToBuffer(target->GetDepth(), {}, 4, row, buffer, 8);
                m_Device->Submit(commands);
                m_Device->WaitIdle();
                if (particle)
                {
                    const auto bytes = buffer->Read(8, 4);
                    uint32_t   packed;
                    std::memcpy(&packed, bytes.data(), sizeof(packed));
                    // D24S8 texel readback carries depth in the low 24 bits.
                    depth = packed & 0xffffffu;
                }
                return buffer->Read(0, 4);
            };
            const auto add = [&](UUID owner, const ViewUI* ui, ParticlePickSample* particle) {
                uint32_t depth = 0;
                if (hidden.count(owner) || view.HidesPart(owner, ui ? SortPart::UI : SortPart::Particle))
                    return;
                if (!target)
                {
                    target = std::make_unique<ViewTarget>(m_Device);
                    empty  = sample(0, nullptr, nullptr, depth);
                }
                if (sample(owner, ui, particle, depth) == empty)
                    return;
                auto& surface  = coveredSurfaces.emplace_back();
                auto& hit      = surface.Sprite;
                hit.LayerOwner = hit.EntityID = owner;
                hit.Part                      = ui ? SortPart::UI : SortPart::Particle;
                hit.EntityTransform = glm::translate(glm::mat4(1), ui ? ui->WorldBounds.Center() : particle->Centre);
                if (ui)
                {
                    if (ui->AlwaysOnTop)
                        topPanels.insert(owner);
                    hit.Transform = ui->Transform *
                                    glm::scale(glm::mat4(1), glm::vec3(ui->Instance->Data()->ReferenceResolution, 1)) *
                                    glm::translate(glm::mat4(1), glm::vec3(.5f, .5f, 0));
                }
                else
                {
                    surface.Depth     = depth;
                    surface.Billboard = HasBillboard(*particle->Emitter);
                }
            };
            for (const auto& ui : world.CollectUIs(eye, hidden))
                if (!ui.Screen && ui.Instance && ui.Instance->Data())
                    add(ui.EntityID, &ui, nullptr);
            if (auto* effects = world.GetVfxWorld())
                for (const auto& [owner, instance] : effects->Instances())
                    if (instance)
                        for (const auto& emitter : instance->Emitters())
                        {
                            ParticlePickSample samplePoint {&emitter};
                            add(owner, nullptr, &samplePoint);
                        }
        }
        auto                  proxies   = world.CollectDraws(0, hidden);
        if (view.HiddenParts)
            proxies.erase(
                std::remove_if(proxies.begin(),
                               proxies.end(),
                               [&](const auto& proxy) { return view.HidesPart(proxy.EntityID, SortPart::Mesh); }),
                proxies.end());
        const size_t meshCount = proxies.size();
        std::vector<SortPart> strips;
        visibility.Scene.sceneCamera = view.Scene.sceneCamera;
        world.CollectRibbons(visibility, hidden);
        for (const auto& ribbon : visibility.Ribbons)
            if (!ribbon.Particle)
            {
                const auto& draw  = ribbon.Draw;
                auto&       proxy = proxies.emplace_back();
                proxy.EntityID    = draw.EntityID;
                proxy.Mesh        = draw.Mesh;
                proxy.Transform   = draw.Transform;
                proxy.Material    = draw.Material;
                proxy.WorldBounds = draw.WorldBounds;
                strips.push_back(draw.Part);
            }
        std::vector<MeshDraw> draws;
        for (size_t i = 0; i < proxies.size(); ++i)
        {
            const auto  resource = view.MeshResources.find(proxies[i].Mesh);
            const auto* mesh     = resource != view.MeshResources.end() ? resource->second.get() :
                                   cache                                ? cache->GetMesh(proxies[i].Mesh, false) :
                                                                          nullptr;
            if (mesh && proxies[i].Section < mesh->Sections.size() &&
                world.IsIsolated(view.Highlights,
                                 proxies[i].EntityID,
                                 proxies[i].InstanceRoot,
                                 mesh->Sections[proxies[i].Section].MaterialSlot))
            {
                if (!mesh->EnsureBuffers())
                    continue;
                draws.push_back({mesh,
                                 proxies[i].Transform,
                                 uint32_t(i + 1),
                                 proxies[i].Section,
                                 cache ? cache->GetSkinningPalette(proxies[i].SkinPose, mesh) :
                                         RenderHardware::Handle<RenderHardware::Buffer>()});
            }
        }
        auto texts = world.CollectTexts(hidden, &view);
        if (view.Picture.SnapText)
            for (auto& text : texts)
                SnapToPicture(text.Transform,
                              view.Scene.sceneCamera.camera.GetProjectionMatrix() * view.Scene.sceneCamera.viewMatrix,
                              view.Viewport,
                              {});
        // Editor selection uses the whole text layout, including whitespace between lines.
        // Surface queries and material drops must still see through gaps in the glyphs.
        const bool pickGlyphs = mode != PickMode::EditorSelection;
        if (pickGlyphs && !texts.empty())
        {
            GetTextRenderer().BeginFrame();
            GetTextRenderer().Upload(texts);
        }
        for (size_t i = 0; i < texts.size(); ++i)
            if (!texts[i].Style.Text.empty() && view.Highlights.Isolate.empty())
            {
                auto draw =
                    GetTextRenderer().BoundsDraw(texts[i], view.Scene.sceneCamera, uint32_t(proxies.size() + i + 1));
                draw.IgnoreDepth = texts[i].Style.AlwaysOnTop;
                draw.DoubleSided = texts[i].Style.DoubleSided;
                if (pickGlyphs)
                {
                    auto        text = texts[i];
                    const auto& eye  = view.Scene.sceneCamera;
                    text.Transform   = TextWorldTransform(text.Style, text.Transform, eye.Position, eye.viewMatrix);
                    draw.Coverage    = [this, text](auto&       commands,
                                                 const auto& storage,
                                                 const auto& projection,
                                                 uint32_t    id,
                                                 const auto& target) {
                        GetTextRenderer().Draw(commands,
                                               text,
                                               projection,
                                                  {},
                                               false,
                                                  {},
                                               0,
                                               0,
                                               false,
                                               storage,
                                               id,
                                               target.DepthStencil.DepthWrite);
                    };
                }
                draws.push_back(draw);
            }
        std::vector<ViewSprite>     sprites;
        std::vector<ViewSpriteMask> masks;
        world.CollectSprites(sprites, hidden, cache.get(), mode == PickMode::MaterialDrop, nullptr, &masks, &view);
        // The legacy editor leaves texture-only quads to the material drop tool.
        // Surface queries and sorted stacks need their actual alpha coverage.
        // Picking has no glow quad of its own. Use the displayed view's tie-break rule.
        const bool sorted    = sorting.Active() || view.HasPlaneGlow;
        const bool pickPlain = stack || mode != PickMode::EditorSelection || sorted;
        for (auto& sprite : sprites)
        {
            PlaceSprite(sprite, view);
            if (pickPlain && sprite.LayerOwner)
                sprite.EntityID = sprite.LayerOwner;
        }
        for (auto& mask : masks)
        {
            PlaceSprite(mask.Sprite, view);
            mask.Sprite.EntityID = mask.Sprite.LayerOwner;
            mask.Sprite.Material = SpriteUnlitMaterialID();
        }
        SortSprites(sprites, view, sorting, true);
        SpriteSelection context;
        context.Sorted = sorted;
        const auto clipFromWorld =
            view.Scene.sceneCamera.camera.GetProjectionMatrix() * view.Scene.sceneCamera.viewMatrix;
        const bool sortCutouts = SortSpriteCutouts(
            sprites, sorted, sorted && HasBillboards(world, view, hidden), [&](const ViewSprite& sprite) {
                return cache ? context.Page(view, *cache, sprite).Bindings.get() : nullptr;
            });
        for (size_t i = 0; i < sprites.size(); ++i)
        {
            const auto& sprite = sprites[i];
            if (!world.IsIsolated(view.Highlights, sprite.EntityID, sprite.InstanceRoot, 0) ||
                (sprite.Material.IsValid() && sprite.Facing.ShadowOnly))
                continue;
            if (stack)
            {
                // Reject only a definite miss before resolving materials and nine-slice pieces.
                auto clip = clipFromWorld * sprite.Transform;
                if (sprite.Deformation)
                {
                    const auto box = sprite.Deformation->ConservativeBounds();
                    clip = glm::scale(glm::translate(clip, box.Center()), glm::vec3(glm::vec2(box.Max - box.Min), 1));
                }
                if (clip[0].w == 0 && clip[1].w == 0 && clip[3].w > 0)
                {
                    const auto scale  = .5f * glm::vec2(view.Viewport) / clip[3].w;
                    const auto center = glm::vec2(clip[3]) * scale + .5f * glm::vec2(view.Viewport);
                    const auto extent = .5f * (glm::abs(glm::vec2(clip[0])) + glm::abs(glm::vec2(clip[1]))) * scale;
                    if (glm::any(glm::greaterThan(glm::abs(glm::vec2(pixel) + .5f - center), extent + 1.f)))
                        continue;
                }
            }
            if (AppendSpriteCoverage(
                    *this, view, cache, sprite, uint32_t(proxies.size() + texts.size() + i + 1), context, draws))
                continue;
            if (sorting.Get({sprite.EntityID, sprite.Part}).Interaction || sprites[i].EntityID == UUID::None ||
                sprites[i].Color.a <= 0)
                continue;
            MeshDraw draw {&GetTextRenderer().BoundsQuad(),
                           glm::translate(sprites[i].Transform, glm::vec3(-0.5f, -0.5f, 0)),
                           uint32_t(proxies.size() + texts.size() + i + 1),
                           0};
            draw.DoubleSided = true;
            draw.IgnoreDepth = true;
            draws.push_back(draw);
        }
        for (auto& [surface, depth, billboard] : coveredSurfaces)
        {
            if (surface.Part == SortPart::Particle)
            {
                // The scene compares D24 against D24. Use the front edge of the sampled bin
                // for ordered billboards so a coplanar D32 pick does not reject a rounded-up tie.
                const auto quad = [](auto projection, auto z) {
                    using Matrix = decltype(projection);
                    using Vector = glm::vec<3, decltype(z)>;
                    return glm::mat4(glm::inverse(projection) * glm::translate(Matrix(1), Vector(0, 0, z * 2 - 1)) *
                                     glm::scale(Matrix(1), Vector(2, 2, 1)));
                };
                const bool ordered = billboard && (sortCutouts || view.HasPlaneGlow);
                surface.Transform  = ordered && depth ?
                                         quad(glm::dmat4(clipFromWorld), (double(depth) - .5) / 0xffffffu) :
                                         quad(clipFromWorld, float(depth) / 0xffffffu);
            }
            sprites.push_back(surface);
            MeshDraw draw {&GetTextRenderer().BoundsQuad(),
                           glm::translate(surface.Transform, glm::vec3(-.5f, -.5f, 0)),
                           uint32_t(proxies.size() + texts.size() + sprites.size()),
                           0};
            draw.SortedBlend = true;
            draw.IgnoreDepth = surface.Part == SortPart::UI && topPanels.count(surface.EntityID);
            draws.push_back(draw);
        }
        {
            const auto projection =
                view.Scene.sceneCamera.camera.GetProjectionMatrix() * view.Scene.sceneCamera.viewMatrix;
            std::map<std::pair<uint64_t, size_t>, bool> coverage;
            const auto                                  visible = [&](SortingSubject id) {
                const auto& item = sorting.Get(id);
                if (!item.Interaction)
                    return true;
                auto [entry, inserted] = coverage.try_emplace({item.Group, item.Layer});
                if (inserted)
                {
                    SpriteSelection       selection;
                    std::vector<MeshDraw> shapes;
                    for (auto& mask : masks)
                        if (mask.Applies(sorting, id) && !mask.Sprite.Pending && mask.Sprite.Color.a > 0)
                        {
                            AppendSpriteCoverage(*this, view, cache, mask.Sprite, 1, selection, shapes, mask.Threshold);
                        }
                    entry->second = m_Picker.Pick(shapes, projection, view.Viewport, pixel) != 0;
                }
                return entry->second == (item.Interaction == 1);
            };
            struct PickOrder
            {
                SortingSubject Owner     = 0;
                float          Distance  = 0;
                bool           Blend     = false;
                bool           Immediate = false;
            };
            std::vector<PickOrder> order(proxies.size() + texts.size() + sprites.size() + 1);
            const auto             distance = [&](glm::vec3 point) {
                return sorting.Distance(point - view.Scene.sceneCamera.Position);
            };
            draws.erase(std::remove_if(draws.begin(),
                                       draws.end(),
                                       [&](MeshDraw& draw) {
                                           auto&  key   = order[draw.ID];
                                           size_t index = draw.ID - 1;
                                           if (index < proxies.size())
                                           {
                                               const auto& proxy   = proxies[index];
                                               auto        found   = view.MaterialResources.find(proxy.Material);
                                               const auto* binding = found != view.MaterialResources.end() ?
                                                                         found->second.Bindings.get() :
                                                                     cache && proxy.Material.IsValid() ?
                                                                         cache->GetMaterialBindings(proxy.Material) :
                                                                         nullptr;
                                               const auto  part =
                                                   index < meshCount ? SortPart::Mesh : strips[index - meshCount];
                                               key              = {{proxy.EntityID, part},
                                                                   distance(proxy.WorldBounds.Center()),
                                                                   binding && IsTransparentMaterial(binding->Render.AlphaMode)};
                                               draw.SortedBlend = key.Blend;
                                               draw.DoubleSided = binding && binding->Render.DoubleSided;
                                               return index >= meshCount && !visible(key.Owner);
                                           }
                                           index -= proxies.size();
                                           if (index < texts.size())
                                           {
                                               const auto& text = texts[index];
                                               draw.SortedBlend = true;
                                               key              = {{text.EntityID, SortPart::Text},
                                                                   distance(glm::vec3(draw.Transform * glm::vec4(.5f, .5f, 0, 1))),
                                                                   true};
                                           }
                                           else
                                           {
                                               const auto& sprite = sprites[index - texts.size()];
                                               const auto  point     = SpriteSortPoint(sprite, sorting);
                                               const bool  immediate =
                                                   !sorted &&
                                                   (sprite.Part == SortPart::Sprite || sprite.Part == SortPart::Tile) &&
                                                   !sprite.Material.IsValid();
                                               if (!sprite.Material.IsValid() && !immediate && !sprite.Deformation)
                                                   draw.SortedBlend = true;
                                               key = {{sprite.EntityID, sprite.Part},
                                                      distance(point),
                                                      draw.SortedBlend || view.HasPlaneGlow || sortCutouts,
                                                      immediate};
                                           }
                                           return !visible(key.Owner);
                                       }),
                        draws.end());
            std::stable_sort(draws.begin(), draws.end(), [&](const MeshDraw& a, const MeshDraw& b) {
                const auto& x = order[a.ID];
                const auto& y = order[b.ID];
                if (!sorted)
                {
                    // Legacy submission runs immediate pictures, opaque geometry, world blends and then effects.
                    if (x.Immediate != y.Immediate)
                        return x.Immediate;
                    if (x.Blend != y.Blend)
                        return !x.Blend;
                    if (!x.Blend)
                        return false;
                    const bool fx = x.Owner.Part == SortPart::Particle, fy = y.Owner.Part == SortPart::Particle;
                    if (fx != fy)
                        return !fx;
                    if (a.IgnoreDepth != b.IgnoreDepth)
                        return !a.IgnoreDepth;
                    return x.Distance > y.Distance;
                }
                if (x.Blend != y.Blend)
                    return !x.Blend;
                if (!x.Blend && (a.ID <= proxies.size() || b.ID <= proxies.size()))
                    return a.ID <= proxies.size() && b.ID > proxies.size();
                return sorting.Before(x.Owner, x.Distance, y.Owner, y.Distance);
            });
        }
        // Picking renders its own unjittered ID/depth target at view.Viewport (display size).
        // No scene-buffer readback occurs here, so display coordinates require no render-size mapping.
        const auto resolve = [&](const PickHit& hit) -> ScenePickHit {
            if (!hit.ID)
                return {};
            if (hit.ID > proxies.size())
            {
                auto index = hit.ID - proxies.size() - 1;
                if (index >= texts.size())
                {
                    index -= texts.size();
                    if (index >= sprites.size())
                        return {};
                    return {
                        sprites[index].EntityID, sprites[index].InstanceRoot, hit.Position, 0, {}, sprites[index].Part};
                }
                return {texts[index].EntityID, texts[index].InstanceRoot, hit.Position, {}, {}};
            }
            const auto& proxy = proxies[hit.ID - 1];
            return {proxy.EntityID, proxy.InstanceRoot, hit.Position, hit.MaterialSlot, hit.Section};
        };
        // Peel the sorted draws, preserving the same masks, geometry, text and UI coverage.
        // Removing the entire owner also removes other slices and mesh sections.
        for (;;)
        {
            const auto hit = resolve(m_Picker.PickSurface(draws, clipFromWorld, view.Viewport, pixel));
            if (!stack)
                return hit;
            if (!hit.EntityID)
                break;
            stack->push_back(hit);
            draws.erase(std::remove_if(draws.begin(),
                                       draws.end(),
                                       [&](const MeshDraw& draw) {
                                           PickHit candidate;
                                           candidate.ID = draw.ID;
                                           return resolve(candidate).EntityID == hit.EntityID;
                                       }),
                        draws.end());
            if (draws.empty())
                break;
            *context.Frame = {};
        }
        return stack->empty() ? ScenePickHit {} : stack->front();
    }
} // namespace Kans

namespace Kans
{
#endif

    UIRenderer& Renderer::GetUIRenderer()
    {
        if (!m_UI)
            m_UI = std::make_unique<UIRenderer>(*this);
        return *m_UI;
    }
    TextRenderer& Renderer::GetTextRenderer()
    {
        if (!m_Text)
            m_Text = std::make_unique<TextRenderer>(*this);
        return *m_Text;
    }
    SpriteBatch& Renderer::GetSpriteBatch()
    {
        if (!m_Sprites)
        {
            m_Sprites = std::make_unique<SpriteBatch>();
            m_Sprites->Init(m_Device);
        }
        return *m_Sprites;
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::CameraPicture {
        8,
        [](unsigned variant) -> Shaders::Source {
            // Camera layers are premultiplied. Published texture samples use straight alpha.
            std::string fragment = R"(#version 450
layout(location=0) in vec2 uv;
layout(set=0,binding=0) uniform sampler2D imageColour;
layout(set=0,binding=1) uniform sampler2D imageDepth;
layout(location=0) out vec4 result;
void main() {
    result = texture(imageColour,uv);
    gl_FragDepth = texture(imageDepth,uv).r;
)";
            if (variant == 7)
                fragment += R"(
    vec2 size = vec2(textureSize(imageColour,0));
    vec2 p = uv * (size+2.0)-1.0;
    gl_FragDepth = texture(imageDepth,p/size).r;
    vec2 steps = max(vec2(1),floor(1.0/fwidth(p)+0.0001));
    vec2 f = fract(p);
    // Linear filtering of the virtual integer enlargement, without an intermediate image.
    vec2 q = floor(p)+0.5+min(f*steps-0.5,vec2(0))+max((f-1.0)*steps+0.5,vec2(0));
    result = texture(imageColour,q/size);
)";
            if (variant == 1 || variant == 3)
                fragment += "if (result.a > 0.0) result.rgb /= result.a;\n";
            if (variant == 2 || variant == 3)
                fragment += "result.rgb = mix(result.rgb / 12.92, pow((result.rgb + 0.055) / 1.055, vec3(2.4)), "
                            "greaterThan(result.rgb, vec3(0.04045)));\n";
            if (variant == 4)
                fragment += "result.rgb = vec3(0);";
            if (variant == 5)
                fragment += "result = vec4(0);";
            fragment += "}";
            if (variant == 6)
                fragment = R"(#version 450
layout(set=0,binding=0) uniform sampler2D priorDepth;
void main() { gl_FragDepth = texelFetch(priorDepth, ivec2(gl_FragCoord.xy), 0).r; }
)";
            return {"Camera composition",
                    R"(#version 450
layout(location=0) out vec2 uv;
void main() {
    uv = vec2((gl_VertexIndex<<1)&2, gl_VertexIndex&2);
    gl_Position = vec4(uv*2-1,0,1);
})",
                    fragment};
        }};
    const Shaders::Family Shaders::Environment {
        4,
        [](unsigned i) -> Shaders::Source {
            switch (i)
            {
                case 0:
                    return {"HdrToCubeMap", SceneShaders::HdrVertex, SceneShaders::HdrFragment};
                case 1:
                    return {"genIrradiance", SceneShaders::IrradianceVertex, SceneShaders::IrradianceFragment};
                case 2:
                    return {"prefilter", SceneShaders::PrefilterVertex, SceneShaders::PrefilterFragment};
                case 3:
                    return {"brdf", SceneShaders::BrdfVertex, SceneShaders::BrdfFragment};
                default:
                    throw std::out_of_range("Unknown environment pass");
            }
        }};
#endif

} // namespace Kans
