#include "kspch.h"
#include "Kans3D/Renderer/2D/SpriteBatch.h"
#include <iostream>
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/RHI/PipelineKey.h"
#include "Kans3D/Renderer/2D/PictureSamplers.h"
#include "Kans3D/Renderer/RenderStatistics.h"
#include "Kans3D/Renderer/Shading/Pipeline/FrameUniforms.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "CanvasPipeline.h"
#include "SpriteDeformation.h"
#include "SpriteLayout.h"

namespace Kans
{
    namespace
    {
        using namespace RenderHardware;
        constexpr uint32_t MaxQuads = 10000;
        struct QuadVertex
        {
            glm::vec3 Position;
            glm::vec4 Color;
            glm::vec2 UV;
            float     Tiling;
            glm::vec4 Tile;
        };
        const char* Vertex   = R"(#version 450
layout(location = 0) in vec3 Position;
layout(location = 1) in vec4 Color;
layout(location = 2) in vec2 UV;
layout(location = 3) in float Tiling;
layout(location = 4) in vec4 Tile;
layout(location = 3) flat out vec4 V_Tile;
layout(set = 0, binding = 0, std140) uniform Frame { mat4 ViewProjection; };
layout(location = 0) out vec4 V_Color;
layout(location = 1) out vec2 V_UV;
layout(location = 2) out float V_Tiling;
void main() {
    gl_Position = ViewProjection * vec4(Position,1);
    V_Color = Color; V_UV = UV; V_Tiling = Tiling; V_Tile = Tile;
})";
        const char* Fragment = R"(#version 450
layout(location = 0) in vec4 V_Color;
layout(location = 1) in vec2 V_UV;
layout(location = 2) in float V_Tiling;
layout(set = 0, binding = 1) uniform sampler2D Image;
layout(location = 0) out vec4 Color;
layout(location = 3) flat in vec4 V_Tile;
void main() {
    if (any(notEqual(V_Tile, vec4(0.0)))) {
        vec2 size = V_Tile.zw - V_Tile.xy;
        vec2 at = V_Tile.xy + fract(V_UV) * size;
        Color = V_Color * textureGrad(Image, at, dFdx(V_UV) * size, dFdy(V_UV) * size);
    } else {
        Color = V_Color * texture(Image,V_UV * V_Tiling);
    }
    if (V_Color.a < 0.0) {
        if ((Color.a / V_Color.a) * V_Color.r < -V_Color.a - 1.0) discard;
        Color = vec4(0);
    }
}
)";
        glm::mat4   Transform(glm::vec3 position, glm::vec2 size, float rotation = 0)
        {
            return glm::translate(glm::mat4(1), position) * glm::rotate(glm::mat4(1), rotation, glm::vec3(0, 0, 1)) *
                   glm::scale(glm::mat4(1), glm::vec3(size, 1));
        }
        constexpr glm::vec2 UV[] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    } // namespace
    struct SpriteBatch::Impl
    {
        std::shared_ptr<Device>                           GPU;
        PictureSamplers                                   Samplers;
        Handle<RenderHardware::Shader>                    Program;
        Handle<BindGroupLayout>                           Layout;
        std::unordered_map<std::string, Handle<Pipeline>> Pipelines;
        Handle<RenderHardware::Texture>                   White;
        Handle<RenderHardware::Buffer>                    Indices, SceneFrame;
        std::vector<QuadVertex>                           Vertices;
        std::vector<std::shared_ptr<FrameUniforms>>       Uploads;
        std::shared_ptr<FrameUniforms>                    Storage;
        Ref<Texture2D>                                    Texture;
        glm::mat4                                         ViewProjection {1};
        SpriteBatch::Statistics                           Stats;
        ImmediatePassState                                State;
        bool                                              InsidePass    = false;
        uint32_t                                          MaskReference = 0;
        std::shared_ptr<Device>                           TargetDevice;
        RenderingDesc                                     Target;
        std::function<void(ViewSpriteBatch)>              BatchSubmission;
        SubmissionSink                                    Submission;
        SampleSink                                        Sampled;
        CommandList*                                      Recording = nullptr;
        uint32_t                                          Width = 0, Height = 0;
    };
    SpriteBatch::SpriteBatch() : m_Data(std::make_unique<Impl>()) {}
    SpriteBatch::~SpriteBatch() = default;
    void SpriteBatch::Append(const glm::mat4&      transform,
                             const Ref<Texture2D>& texture,
                             const glm::vec4&      color,
                             const glm::vec2*      uv,
                             float                 tiling,
                             glm::vec4             bounds,
                             glm::vec4             tile)
    {
        // Consecutive quads with the same texture share one draw. Flushing on a
        // texture change preserves blend order without descriptor arrays/indexing.
        if (m_Data->Vertices.size() == MaxQuads * 4 || m_Data->Texture != texture)
            SpriteBatch::Flush();
        m_Data->Texture                 = texture;
        const glm::vec4 positions[]     = {{bounds.x, bounds.y, 0, 1},
                                           {bounds.z, bounds.y, 0, 1},
                                           {bounds.z, bounds.w, 0, 1},
                                           {bounds.x, bounds.w, 0, 1}};
        for (uint32_t i = 0; i < 4; ++i)
            m_Data->Vertices.push_back({glm::vec3(transform * positions[i]), color, uv[i], tiling, tile});
        ++m_Data->Stats.QuadCount;
    }
    void SpriteBatch::DrawSprite(const ViewSprite& s)
    {
        if (s.Deformation)
        {
            // Stencil writers and immediate fallbacks share the quad index buffer.
            // Repeat the last corner to leave one triangle per quad.
            const auto& mesh = s.Deformation->Geometry->Source->GetGeometry();
            for (size_t i = 0; i < mesh.Indices.size(); i += 3)
            {
                if (m_Data->Vertices.size() == MaxQuads * 4 || m_Data->Texture != s.Texture)
                    Flush();
                m_Data->Texture = s.Texture;
                for (auto corner : {0, 1, 2, 2})
                {
                    auto index = mesh.Indices[i + corner];
                    auto point = s.Transform * glm::vec4(s.Deformation->Point(index), 1);
                    auto uv    = mesh.Vertices[index].UV;
                    m_Data->Vertices.push_back(
                        {glm::vec3(point),
                         s.Color,
                         glm::mix(glm::vec2(s.UVRect), glm::vec2(s.UVRect.z, s.UVRect.w), glm::vec2(uv[0], uv[1])),
                         1,
                         {}});
                }
                ++m_Data->Stats.QuadCount;
            }
            return;
        }
        if (!s.Layout)
            return DrawSprite(s.Transform, s.Texture, s.Color, s.TilingFactor, s.UVRect, s.FlipX, s.FlipY);
        SliceSprite(*s.Layout, s.UVRect, s.FlipX, s.FlipY, [&](glm::vec4 b, glm::vec4 rect, glm::vec2 repeat) {
            const bool      tiled    = repeat != glm::vec2(1);
            const auto      uv       = tiled ? glm::vec4(0, 0, repeat) : rect;
            const glm::vec2 points[] = {{uv.x, uv.y}, {uv.z, uv.y}, {uv.z, uv.w}, {uv.x, uv.w}};
            Append(s.Transform, s.Texture, s.Color, points, 1.f, b, tiled ? rect : glm::vec4(0));
        });
    }

    void SpriteBatch::DrawSprite(const glm::mat4&      t,
                                 const Ref<Texture2D>& image,
                                 const glm::vec4&      c,
                                 float                 tiling,
                                 glm::vec4             rect,
                                 bool                  flipX,
                                 bool                  flipY)
    {
        if (flipX)
            std::swap(rect.x, rect.z);
        if (flipY)
            std::swap(rect.y, rect.w);
        const glm::vec2 uv[] = {{rect.x, rect.y}, {rect.z, rect.y}, {rect.z, rect.w}, {rect.x, rect.w}};
        Append(t, image, c, uv, tiling);
    }
    void SpriteBatch::Init(std::shared_ptr<Device> device)
    {
        if (m_Data->GPU)
            return;
        m_Data->GPU = device ? std::move(device) : m_Data->TargetDevice;
        if (!m_Data->GPU)
        {
            m_Data->GPU = RenderHardware::GetSharedDevice();
        }
        auto result = Shaders::Sprite().Create(*m_Data->GPU);
        if (auto* error = std::get_if<AssetError>(&result))
        {
            if (Log::GetCoreLogger())
                CORE_ERROR("{}", error->Message);
            else
                std::cerr << error->Message << std::endl;
            return;
        }
        m_Data->Program = std::get<Handle<RenderHardware::Shader>>(std::move(result));
        m_Data->Layout  = m_Data->GPU->CreateBindGroupLayout(
            {0, {{0, BindingType::UniformBuffer}, {1, BindingType::CombinedTextureSampler}}});
        std::vector<uint32_t> indices;
        indices.reserve(MaxQuads * 6);
        for (uint32_t i = 0; i < MaxQuads; ++i)
            for (uint32_t n : {0u, 1u, 2u, 2u, 3u, 0u})
                indices.push_back(i * 4 + n);
        m_Data->Indices =
            m_Data->GPU->CreateBuffer({indices.size() * sizeof(uint32_t), BufferUsage::Index, MemoryUsage::Upload});
        m_Data->Indices->Write(0, indices.data(), indices.size() * sizeof(uint32_t));
        TextureDesc desc;
        desc.Usage      = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::CopyDestination;
        m_Data->White   = m_Data->GPU->CreateTexture(desc);
        auto     buffer = m_Data->GPU->CreateBuffer({4, BufferUsage::CopySource, MemoryUsage::Upload});
        uint32_t white  = 0xffffffff;
        buffer->Write(0, &white, 4);
        auto copy = m_Data->GPU->CreateCommandList();
        copy->CopyBufferToTexture(buffer, 0, m_Data->White);
        m_Data->GPU->Submit(copy);
        m_Data->Vertices.reserve(MaxQuads * 4);
    }
    void SpriteBatch::SetTarget(std::shared_ptr<Device> device, const RenderingDesc& target)
    {
        m_Data->TargetDevice = std::move(device);
        m_Data->Target       = target;
        for (auto& color : m_Data->Target.Colors)
            color.Load = LoadOp::Load;
        m_Data->Target.Depth.Load = LoadOp::Load;
        const auto& desc          = m_Data->Target.Colors.at(0).Target->GetDesc();
        m_Data->Width             = std::max(1u, desc.Width >> m_Data->Target.Colors[0].Subresource.Mip);
        m_Data->Height            = std::max(1u, desc.Height >> m_Data->Target.Colors[0].Subresource.Mip);
    }
    void SpriteBatch::SetSubmissionSink(SubmissionSink sink)
    {
        m_Data->BatchSubmission = {};
        m_Data->Submission      = std::move(sink);
    }
    void SpriteBatch::SetBatchSubmissionSink(std::function<void(ViewSpriteBatch)> sink)
    {
        m_Data->Submission      = {};
        m_Data->BatchSubmission = std::move(sink);
    }
    void SpriteBatch::SetCommandList(CommandList* commands, SampleSink sampled)
    {
        m_Data->Recording = commands;
        m_Data->Sampled   = std::move(sampled);
    }
    void SpriteBatch::ClearTarget()
    {
        m_Data->BatchSubmission = {};
        m_Data->Submission      = {};
        SetCommandList(nullptr);
        m_Data->Target     = {};
        m_Data->Storage.reset();
        m_Data->TargetDevice.reset();
        m_Data->SceneFrame.reset();
    }
    void SpriteBatch::BeginScene(const OrthographicCamera& camera, ImmediatePassState state)
    {
        BeginScene(Camera(camera.GetViewProjectionMatrtix()), glm::mat4(1), state);
    }
    void SpriteBatch::BeginScene(const Camera& camera, const glm::mat4& view, ImmediatePassState state)
    {
        m_Data->Vertices.clear();
        m_Data->Texture.reset();
        m_Data->SceneFrame.reset();
        m_Data->State = state;
        m_Data->ViewProjection =
            DeviceProjection(camera.GetProjectionMatrix() * view, m_Data->GPU->GetCoordinateConventions());
    }
    void SpriteBatch::WriteMask(CommandList&         commands,
                                const RenderingDesc& target,
                                const RenderView&    view,
                                SortingSubject       owner,
                                const glm::mat4&     projection)
    {
        // Use the existing sprite program and buffers inside the receiver's rendering scope.
        // Keep the recorded batch and upload state of other views independent.
        SpriteBatch writer;
        auto&       state = *writer.m_Data;
        state.GPU         = m_Data->GPU;
        state.Program     = m_Data->Program;
        state.Layout      = m_Data->Layout;
        state.Indices     = m_Data->Indices;
        state.White       = m_Data->White;
        writer.SetTarget(state.GPU, target);
        writer.SetCommandList(&commands);
        state.InsidePass     = true;
        state.State          = {false, false, CompareOp::Always, 0};
        state.ViewProjection = glm::mat4(1);
        writer.DrawQuad(glm::scale(glm::mat4(1), glm::vec3(2)), glm::vec4(1));
        writer.Flush();
        state.MaskReference = 2;
        state.SceneFrame.reset();
        state.ViewProjection = projection;
        for (const auto& mask : view.SpriteMasks)
        {
            const auto& sprite = mask.Sprite;
            if (!mask.Applies(view.Sorting, owner) || sprite.Pending || sprite.Color.a <= 0 ||
                (!sprite.Texture && sprite.TextureAsset.IsValid()))
                continue;
            auto shape  = sprite;
            shape.Color = glm::vec4(sprite.Color.a, 1, 1, -1.f - mask.Threshold);
            writer.DrawSprite(shape);
        }
        writer.EndScene();
    }

    void SpriteBatch::EndScene()
    {
        Flush();
        if (m_Data->Storage)
            m_Data->Storage->End();
        m_Data->Storage.reset();
        m_Data->SceneFrame.reset();
    }
    void SpriteBatch::Shutdown()
    {
        ClearTarget();
        if (m_Data->GPU)
            m_Data->GPU->WaitIdle();
        *m_Data = {};
    }
    void   ConfigureSpritePipeline(RenderHardware::PipelineDesc& desc, const ImmediatePassState& state)
    {
        using namespace RenderHardware;
        desc.VertexBindings            = {{0, sizeof(QuadVertex), false}};
        desc.Attributes                = {{0, 0, offsetof(QuadVertex, Position), VertexFormat::Float3},
                                          {1, 0, offsetof(QuadVertex, Color), VertexFormat::Float4},
                                          {2, 0, offsetof(QuadVertex, UV), VertexFormat::Float2},
                                          {3, 0, offsetof(QuadVertex, Tiling), VertexFormat::Float},
                                          {4, 0, offsetof(QuadVertex, Tile), VertexFormat::Float4}};
        desc.Rasterizer.Cull           = CullMode::None;
        desc.DepthStencil.DepthTest    = desc.HasDepthStencil;
        desc.DepthStencil.DepthWrite   = desc.HasDepthStencil && state.DepthWrite;
        desc.DepthStencil.DepthCompare = state.DepthCompare;
        BlendState blend;
        blend.Enabled   = state.Blend;
        blend.WriteMask = state.WriteMask;
        // Preserve the original straight-alpha equation, including target alpha.
        blend.SourceAlpha      = state.Erase ? BlendFactor::Zero : BlendFactor::SourceAlpha;
        blend.DestinationAlpha = BlendFactor::OneMinusSourceAlpha;
        blend.SourceColor      = state.Erase ? BlendFactor::Zero : BlendFactor::SourceAlpha;
        blend.DestinationColor = BlendFactor::OneMinusSourceAlpha;
        desc.Blends.assign(desc.ColorFormats.size(), blend);
    }

    void SpriteBatch::Flush()
    {
        if (m_Data->Vertices.empty())
            return;
        if (!m_Data->Program || m_Data->Target.Colors.empty())
            throw std::logic_error("Renderer2D requires an RHI target and initialized shader");
        if (m_Data->TargetDevice != m_Data->GPU)
            throw std::logic_error("Renderer2D target belongs to another device");
        auto&       device = *m_Data->GPU;
        auto        image  = m_Data->White;
        SamplerDesc sampling;
        if (m_Data->Texture)
        {
            image    = m_Data->Texture->GetResource();
            sampling = m_Data->Texture->GetSampling();
        }
        if (m_Data->Sampled)
            m_Data->Sampled(image);
        if (!m_Data->Storage)
            m_Data->Storage = FrameUniforms::Acquire(m_Data->Uploads);
        auto vertices = m_Data->Storage->AcquireBuffer(
            device, {m_Data->Vertices.size() * sizeof(QuadVertex), BufferUsage::Vertex, MemoryUsage::Upload});
        vertices->Write(0, m_Data->Vertices.data(), m_Data->Vertices.size() * sizeof(QuadVertex));
        // Texture runs in one scene share an immutable projection. Recorded batches
        // can be jittered independently when replayed, so keep their private buffers.
        auto frame = m_Data->BatchSubmission ? Handle<RenderHardware::Buffer> {} : m_Data->SceneFrame;
        if (!frame)
        {
            frame = m_Data->Storage->AcquireBuffer(
                device, {sizeof(glm::mat4), BufferUsage::Uniform, MemoryUsage::Upload});
            frame->Write(0, &m_Data->ViewProjection, sizeof(glm::mat4));
            if (!m_Data->BatchSubmission)
                m_Data->SceneFrame = frame;
        }
        PipelineDesc desc;
        desc.Program         = m_Data->Program;
        desc.Samples         = m_Data->Target.Colors[0].Target->GetDesc().Samples;
        desc.GroupLayouts    = {m_Data->Layout};
        desc.HasDepthStencil = bool(m_Data->Target.Depth.Target);
        if (desc.HasDepthStencil)
            desc.DepthStencilFormat = m_Data->Target.Depth.Target->GetDesc().PixelFormat;
        for (const auto& color : m_Data->Target.Colors)
            desc.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
        ConfigureSpritePipeline(desc, m_Data->State);
        if (m_Data->InsidePass)
            ConfigureMaskWrite(desc, m_Data->MaskReference);
        auto  owned    = m_Data->Recording ? Handle<CommandList> {} : device.CreateCommandList();
        auto* commands = m_Data->Recording ? m_Data->Recording : owned.get();
        commands->Retain(m_Data->Storage);
        if (!m_Data->InsidePass)
            commands->BeginRendering(m_Data->Target);
        commands->SetViewport({0, 0, float(m_Data->Width), float(m_Data->Height)});
        auto& pipeline = m_Data->Pipelines[Detail::PipelineKey(desc)];
        if (!pipeline)
            pipeline = device.CreatePipeline(desc);
        commands->BindPipeline(pipeline);
        auto group = device.CreateBindGroup(
            {m_Data->Layout,
             {{0, frame, 0, sizeof(glm::mat4), {}, {}}, {1, {}, 0, 0, image, m_Data->Samplers.Get(device, sampling)}}});
        commands->BindGroup(group);
        commands->BindVertexBuffers({{0, vertices, 0}});
        commands->BindIndexBuffer(m_Data->Indices, IndexType::Uint32);
        commands->DrawIndexed(uint32_t(m_Data->Vertices.size() / 4) * 6);
        if (!m_Data->InsidePass)
            commands->EndRendering();
        if (owned)
        {
            if (m_Data->BatchSubmission)
            {
                auto record = [gpu = m_Data->GPU,
                               storage = m_Data->Storage,
                               pipeline,
                               group,
                               vertices,
                               indices = m_Data->Indices,
                               count   = uint32_t(m_Data->Vertices.size() / 4) * 6](const RenderingDesc& target,
                                                                                  glm::uvec2           size) {
                    auto list = gpu->CreateCommandList();
                    list->Retain(storage);
                    list->BeginRendering(target);
                    list->SetViewport({0, 0, float(size.x), float(size.y)});
                    list->SetScissor({0, 0, size.x, size.y});
                    list->BindPipeline(pipeline);
                    list->BindGroup(group);
                    list->BindVertexBuffers({{0, vertices, 0}});
                    list->BindIndexBuffer(indices, IndexType::Uint32);
                    list->DrawIndexed(count);
                    list->EndRendering();
                    return list;
                };
                m_Data->BatchSubmission({owned, image, frame, m_Data->ViewProjection, std::move(record)});
            }
            else if (m_Data->Submission)
                m_Data->Submission(owned, image);
            else
                device.Submit(owned);
        }
        ++m_Data->Stats.DrawCalls;
        m_Data->Vertices.clear();
        m_Data->Texture.reset();
    }
    void SpriteBatch::DrawQuad(const glm::vec2& p, const glm::vec2& s, const glm::vec4& c)
    {
        DrawQuad(glm::vec3(p, 0), s, c);
    }
    void SpriteBatch::DrawQuad(const glm::vec3& p, const glm::vec2& s, const glm::vec4& c)
    {
        DrawQuad(Transform(p, s), c);
    }
    void SpriteBatch::DrawQuad(const glm::mat4& t, const glm::vec4& c) { Append(t, {}, c, UV, 1); }
    void SpriteBatch::DrawQuad(const glm::vec2&      p,
                               const glm::vec2&      s,
                               const Ref<Texture2D>& image,
                               const glm::vec4&      c,
                               float                 tiling)
    {
        DrawQuad(glm::vec3(p, 0), s, image, c, tiling);
    }
    void SpriteBatch::DrawQuad(const glm::vec3&      p,
                               const glm::vec2&      s,
                               const Ref<Texture2D>& image,
                               const glm::vec4&      c,
                               float                 tiling)
    {
        DrawQuad(Transform(p, s), image, c, tiling);
    }
    void SpriteBatch::DrawQuad(const glm::mat4& t, const Ref<Texture2D>& image, const glm::vec4& c, float tiling)
    {
        Append(t, image, c, UV, tiling);
    }
    void SpriteBatch::DrawQuad(const glm::vec2&         p,
                               const glm::vec2&         s,
                               const Ref<SubTexture2D>& image,
                               const glm::vec4&         c,
                               float                    tiling)
    {
        DrawQuad(glm::vec3(p, 0), s, image, c, tiling);
    }
    void SpriteBatch::DrawQuad(const glm::vec3&         p,
                               const glm::vec2&         s,
                               const Ref<SubTexture2D>& image,
                               const glm::vec4&         c,
                               float                    tiling)
    {
        DrawQuad(Transform(p, s), image, c, tiling);
    }
    void SpriteBatch::DrawQuad(const glm::mat4& t, const Ref<SubTexture2D>& image, const glm::vec4& c, float tiling)
    {
        Append(t, image->GetTexture(), c, image->GetCroods(), tiling);
    }
    void SpriteBatch::DrawRotateQuad(const glm::vec2& p, float r, const glm::vec2& s, const glm::vec4& c)
    {
        DrawRotateQuad(glm::vec3(p, 1), r, s, c);
    }
    void SpriteBatch::DrawRotateQuad(const glm::vec3& p, float r, const glm::vec2& s, const glm::vec4& c)
    {
        DrawQuad(Transform(p, s, r), c);
    }
    void SpriteBatch::DrawRotateQuad(const glm::vec2&      p,
                                     float                 r,
                                     const glm::vec2&      s,
                                     const Ref<Texture2D>& image,
                                     const glm::vec4&      c,
                                     float                 tiling)
    {
        DrawRotateQuad(glm::vec3(p, 1), r, s, image, c, tiling);
    }
    void SpriteBatch::DrawRotateQuad(const glm::vec3&      p,
                                     float                 r,
                                     const glm::vec2&      s,
                                     const Ref<Texture2D>& image,
                                     const glm::vec4&      c,
                                     float                 tiling)
    {
        DrawQuad(Transform(p, s, r), image, c, tiling);
    }
    void                     SpriteBatch::ResetStats() { m_Data->Stats = {}; }
    SpriteBatch::Statistics& SpriteBatch::GetStats() { return m_Data->Stats; }
    void                     SpriteBatch::FlushAndReset() { Flush(); }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Sprite {1, [](unsigned) -> Shaders::Source {
                                               return {"Renderer2D", Vertex, Fragment};
                                           }};
#endif

} // namespace Kans
