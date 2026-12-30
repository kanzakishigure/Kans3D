#include "kspch.h"
#include "UIPreviewRenderer.h"
#include "Kans3D/Renderer/2D/UIRenderer.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/ViewTarget.h"

namespace Kans
{
    namespace RH = RenderHardware;
    namespace
    {
        const char* BackgroundVertex = R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2 - 1, 0, 1);
})";
        const char* GridFragment     = R"(#version 450
layout(set=0,binding=0,std140) uniform Background { vec4 Light; vec4 Dark; } p;
layout(location=0) out vec4 color;
void main() {
    vec2 cell = floor(gl_FragCoord.xy / p.Light.a);
    color = vec4(mix(p.Dark.rgb, p.Light.rgb, mod(cell.x + cell.y, 2)), 1);
})";
        const char* TextureFragment  = R"(#version 450
layout(set=0,binding=0,std140) uniform Background { vec4 Size; } p;
layout(set=0,binding=1) uniform sampler2D image;
layout(location=0) out vec4 color;
void main() {
    vec4 sampleColor = texture(image, gl_FragCoord.xy / p.Size.xy);
    vec3 rgb = sampleColor.rgb;
    // Display outputs are stored as sRGB bytes in an UNORM texture.
    if (p.Size.z != 0)
        rgb = mix(rgb / 12.92, pow((rgb + .055) / 1.055, vec3(2.4)), greaterThan(rgb, vec3(.04045)));
    color = vec4(rgb * sampleColor.a, sampleColor.a);
})";

        glm::uvec2 ClampSize(glm::uvec2 size)
        {
            constexpr uint32_t limit   = 4096;
            const auto         longest = std::max(size.x, size.y);
            if (longest > limit)
                for (int axis = 0; axis < 2; ++axis)
                    size[axis] =
                        uint32_t(std::max<uint64_t>(1, (uint64_t(size[axis]) * limit + longest / 2) / longest));
            return size;
        }

        glm::vec3 ToLinear(glm::vec3 color)
        {
            for (int channel = 0; channel < 3; ++channel)
            {
                const float c  = color[channel];
                color[channel] = c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
            }
            return color;
        }
    } // namespace

    UIPreviewRenderer::UIPreviewRenderer(std::shared_ptr<Renderer> renderer, std::shared_ptr<RenderAssetCache> assets) :
        m_Renderer(std::move(renderer)), m_Assets(std::move(assets)),
        m_AssetChanges(m_Assets ? m_Assets->GetAssetManager().ObserveChanges() : nullptr),
        m_Target(std::make_unique<ViewTarget>(m_Renderer->GetDevice(), 1, false)),
        m_UI(std::make_unique<UIRenderer>(*m_Renderer))
    {}
    UIPreviewRenderer::~UIPreviewRenderer() = default;

    UIPreviewResult UIPreviewRenderer::Render(const std::shared_ptr<UIInstance>& instance,
                                              const UIPreviewOptions&            options)
    {
        if (!instance || !options.Size.x || !options.Size.y)
            return {};
        auto effective = options;
        effective.Size = ClampSize(effective.Size);
        UIPreviewResult result;
        m_Target->TryRender("UI preview", [&] {
            const auto revision      = instance->RenderRevision();
            const bool sourceChanged = m_Source.lock() != instance || m_SourceRevision != revision;
            if (sourceChanged)
            {
                m_Snapshot       = instance->CreatePreviewSnapshot();
                m_Source         = instance;
                m_SourceRevision = revision;
                m_LastOptions.reset();
            }
            bool assetsChanged = false;
            if (m_AssetChanges)
                for (auto id : m_AssetChanges->Drain())
                    assetsChanged |= m_Dependencies.count(id) != 0;
            if (!assetsChanged)
                for (const auto& [id, image] : m_StreamedTextures)
                    assetsChanged |= image != m_Assets->GetStreamedTextureResource(id);

            auto        refresh   = m_Snapshot->Refresh();
            const auto* refreshed = std::get_if<bool>(&refresh);
            if (!m_ReadsTime)
                effective.Time = 0;
            if (!m_LastOptions || !(*m_LastOptions == effective) || (refreshed && *refreshed) || assetsChanged ||
                m_PendingGlyphs)
            {
                m_LastOptions.reset();
                std::vector<ViewUI> views(1);
                views.front().Instance = m_Snapshot;
                UIRenderer::StaticPreview preview;
                preview.Override    = effective.StateOverride ? &*effective.StateOverride : nullptr;
                const auto layout = glm::max(effective.LayoutSize.value_or(effective.Size), glm::uvec2(1));
                const auto scale = glm::vec2(effective.Size) / glm::vec2(layout);
                views.front().Transform[0][0] = scale.x;
                views.front().Transform[1][1] = scale.y;
                m_ResourcesComplete           = m_UI->Prepare(views, m_Assets.get(), layout, &preview, options.Time);
                m_ReadsTime                   = preview.ReadsTime;
                effective.Time                = m_ReadsTime ? options.Time : 0;
                m_Dependencies      = std::move(preview.Dependencies);
                m_StreamedTextures  = std::move(preview.StreamedTextures);
                m_PendingGlyphs     = preview.PendingGlyphs;
                m_Target->Resize(effective.Size);
                Draw(views.front(), effective);
                ++m_RenderCount;
                m_LastOptions = effective;
            }
            result = {m_Target->GetColors()[0], effective.Size, refreshed && m_ResourcesComplete};
        });
        return result;
    }

    UIPreviewResult UIPreviewRenderer::RenderMaterial(const GpuShader&           shader,
                                                      const GpuMaterialBindings& bindings,
                                                      glm::uvec2                 size,
                                                      float                      time)
    {
        UIData data;
        data.ReferenceResolution = glm::vec2(size);
        UIWidget picture;
        picture.ID         = 1;
        picture.Name       = "Preview";
        picture.Type       = UIWidgetType::Image;
        picture.Rect.Pivot = {0, 0};
        picture.Rect.Size  = glm::vec2(size);
        data.Widgets.push_back(picture);
        std::vector<ViewUI> views(1);
        views.front().Instance = std::make_shared<UIInstance>(CreateRef<UIAsset>(std::move(data)));
        if (std::holds_alternative<AssetError>(views.front().Instance->Refresh()))
            return {};
        UIRenderer::StaticPreview preview;
        preview.Shader         = &shader;
        preview.Bindings       = &bindings;
        const bool       ready = m_UI->Prepare(views, m_Assets.get(), size, &preview, time);
        UIPreviewOptions options;
        options.Size       = size;
        options.Background = UIPreviewBackground::Grid {};
        m_Target->Resize(size);
        Draw(views.front(), options);
        m_LastOptions.reset();
        return {m_Target->GetColors()[0], size, ready};
    }

    void UIPreviewRenderer::Draw(const ViewUI& view, const UIPreviewOptions& options)
    {
        RenderGraph graph;
        const auto& outputImage         = m_Target->GetColors()[0];
        const auto  output              = graph.ImportTexture("UI preview output", outputImage);
        auto        desc                = outputImage->GetDesc();
        desc.PixelFormat                = RH::Format::RGBA8Srgb;
        desc.Usage                      = RH::TextureUsage::RenderTarget | RH::TextureUsage::CopySource;
        const auto            composite = graph.CreateTexture("UI preview sRGB composite", desc);
        std::vector<GraphUse> uses {{composite, GraphAccess::ColorWrite}};
        const auto            sample = [&](const auto& image) {
            auto input = graph.ImportTexture("UI preview image", image);
            if (std::none_of(uses.begin(), uses.end(), [&](const auto& use) { return use.Texture == input; }))
                uses.push_back({input, GraphAccess::SampledRead});
        };
        for (const auto& image : m_UI->Textures())
            sample(image);
        if (const auto* texture = std::get_if<UIPreviewBackground::Texture>(&options.Background);
            texture && texture->Image)
            sample(texture->Image);

        m_UI->AddScreenPasses(graph,
                              "UI preview composite",
                              std::move(uses),
                              options.Size,
                              &view,
                              1,
                              [&](auto& context, RH::RenderingDesc& target) {
                                  RH::ColorAttachment color;
                                  color.Target = context.Texture(composite);
                                  color.Load   = RH::LoadOp::Clear;
                                  if (const auto* solid = std::get_if<UIPreviewBackground::Color>(&options.Background))
                                  {
                                      const auto rgb   = ToLinear(glm::vec3(solid->Value)) * solid->Value.a;
                                      color.ClearColor = {rgb.r, rgb.g, rgb.b, solid->Value.a};
                                  }
                                  target.Colors.push_back(color);
                                  const auto size = options.Size;
                                  context.Commands.BeginRendering(target);
                                  context.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
                                  context.Commands.SetScissor({0, 0, size.x, size.y});
                                  DrawBackground(context.Commands, options);
                              });
        // As in the game screen pass, preserve the encoded bytes for display.
        graph.AddPass("UI preview display copy",
                      {{composite, GraphAccess::TransferRead}, {output, GraphAccess::TransferWrite}},
                      [=](auto& context) {
                          context.Commands.CopyTexture(context.Texture(composite), {}, context.Texture(output));
                      });
        graph.ExportTexture(output);
        graph.Compile(&m_Target->GetGraphCompileCache());
        graph.Execute(*m_Renderer->GetDevice(), m_Target->GetTransientPool());
    }

    void UIPreviewRenderer::DrawBackground(RH::CommandList& commands, const UIPreviewOptions& options)
    {
        const auto* grid    = std::get_if<UIPreviewBackground::Grid>(&options.Background);
        const auto* texture = std::get_if<UIPreviewBackground::Texture>(&options.Background);
        if (!grid && (!texture || !texture->Image))
            return;

        auto  device   = m_Renderer->GetDevice();
        auto& pipeline = grid ? m_GridPipeline : m_TexturePipeline;
        if (!pipeline)
        {
            RH::BindGroupLayoutDesc layout {0, {{0, RH::BindingType::UniformBuffer}}};
            if (texture)
            {
                layout.Entries.push_back({1, RH::BindingType::CombinedTextureSampler});
                RH::SamplerDesc sampler;
                sampler.U = sampler.V = RH::AddressMode::ClampToEdge;
                m_BackgroundSampler   = device->CreateSampler(sampler);
            }
            RH::PipelineDesc desc;
            desc.Program         = m_Renderer->GetInternalProgram(grid ? "UI preview grid" : "UI preview texture",
                                                                  BackgroundVertex,
                                                                  grid ? GridFragment : TextureFragment);
            desc.GroupLayouts    = {device->CreateBindGroupLayout(layout)};
            desc.ColorFormats    = {RH::Format::RGBA8Srgb};
            desc.Rasterizer.Cull = RH::CullMode::None;
            desc.Blends.resize(1);
            pipeline = m_Renderer->CachedPipeline(desc);
        }

        std::array<glm::vec4, 2> data {};
        if (grid)
        {
            data[0] = {ToLinear(grid->Light), float(std::max(1u, grid->CellSize))};
            data[1] = {ToLinear(grid->Dark), 0};
        }
        else
            data[0] = {float(options.Size.x),
                       float(options.Size.y),
                       texture->Image->GetDesc().PixelFormat == RH::Format::RGBA8Unorm ? 1.f : 0.f,
                       0};
        auto uniform = device->CreateBuffer({sizeof(data), RH::BufferUsage::Uniform, RH::MemoryUsage::Upload});
        uniform->Write(0, data.data(), sizeof(data));
        RH::BindGroupDesc group {pipeline->GetDesc().GroupLayouts[0], {{0, uniform}}};
        if (texture)
            group.Entries.push_back({1, {}, 0, 0, texture->Image, m_BackgroundSampler});
        commands.BindPipeline(pipeline);
        commands.BindGroup(device->CreateBindGroup(group));
        commands.Draw(3);
    }
} // namespace Kans
