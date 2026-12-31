#include "kspch.h"
#include "Temporal.h"
#include <mutex>
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Renderer/Graph/PreparedGraphicsCommands.h"
#include "Kans3D/Renderer/Shading/Material/DepthNormals.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/Renderer/Shading/Deformation/SkinningSource.h"
#include "Kans3D/Renderer/Shading/Pipeline/ViewPipeline.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Material/MaterialPass.h"

namespace Kans
{
    uint32_t JitterPhaseCount(uint32_t displayWidth, uint32_t renderWidth)
    {
        if (!displayWidth || !renderWidth)
            throw std::invalid_argument("Jitter requires nonzero widths");
        const double ratio = double(displayWidth) / renderWidth;
        const double count = std::round(8 * ratio * ratio);
        if (count > UINT32_MAX)
            throw std::overflow_error("Jitter phase count overflow");
        return std::max(1u, uint32_t(count));
    }
    glm::vec2 JitterOffset(uint64_t frameIndex, uint32_t phaseCount)
    {
        if (!phaseCount)
            throw std::invalid_argument("Jitter requires a phase count");
        const auto halton = [](uint64_t index, uint32_t base) {
            float value = 0, fraction = 1;
            while (index)
            {
                fraction /= base;
                value += fraction * (index % base);
                index /= base;
            }
            return value;
        };
        const uint64_t index = frameIndex % phaseCount + 1;
        return {halton(index, 2) - .5f, halton(index, 3) - .5f};
    }
    glm::mat4 JitterProjection(const glm::mat4& projection, glm::vec2 clipOffset)
    {
        glm::mat4 translation(1);
        translation[3][0] = clipOffset.x;
        translation[3][1] = clipOffset.y;
        return translation * projection;
    }
    void RenderFrame::PrepareTemporal()
    {
        const bool shadows = TraceShadows && World.Settings.RayTracedShadows.Denoise;
        TemporalActive = shadows || (Samples == 1 && (View.EffectiveAA == AntiAliasing::TAA || View.TemporalJitter ||
                                          View.Velocity || View.Environment.AmbientOcclusion.Enabled ||
                                          HasReflections() ||
                                          View.DebugBuffer == RenderView::DebugBuffer::Velocity));
        VelocityActive =
            TemporalActive &&
            (shadows || View.EffectiveAA == AntiAliasing::TAA || View.Velocity || View.Environment.AmbientOcclusion.Enabled ||
             HasReflections() || View.DebugBuffer == RenderView::DebugBuffer::Velocity);
        if (!TemporalActive)
        {
            Output.InvalidateTemporalHistory();
            return;
        }
        auto&      state      = Output.GetTemporalState();
        const auto projection = View.Scene.sceneCamera.camera.GetProjectionMatrix();
        const auto current =
            DeviceProjection(projection * View.Scene.sceneCamera.viewMatrix, GetDevice()->GetCoordinateConventions());
        state.Reset =
            !state.Valid || View.CameraCut || state.Projection != projection || state.World != World.GetIdentity();
        state.Previous    = state.Reset ? current : state.Current;
        state.Current     = current;
        state.Projection  = projection;
        state.Valid       = true;
        state.World       = World.GetIdentity();
        state.Frame       = Output.GetFrameNumber();
        const auto jitter =
            (View.TemporalJitter || View.EffectiveAA == AntiAliasing::TAA) ?
                JitterOffset(state.Frame - 1,
                             JitterPhaseCount(DisplayFrame ? DisplayFrame->View.Viewport.x : Output.GetSize().x,
                                              View.Viewport.x)) :
                glm::vec2(0);
        Output.SetJitter(jitter);
        state.Jitter = glm::vec4(jitter, 2.f * jitter / glm::vec2(View.Viewport));
        state.PruneObjects(state.Frame);
    }
    void RenderFrame::ApplyTemporalUniforms(EngineFrameUniforms& frame) const
    {
        if (!TemporalActive)
            return;
        auto& state                          = Output.GetTemporalState();
        frame.ViewProjectionNoJitter         = state.Current;
        frame.PreviousViewProjectionNoJitter = state.Previous;
        frame.Jitter                         = state.Jitter;
        if (View.TemporalJitter || View.EffectiveAA == AntiAliasing::TAA)
        {
            frame.ViewProjection = JitterProjection(frame.ViewProjection, glm::vec2(state.Jitter.z, state.Jitter.w));
            frame.Projection     = JitterProjection(frame.Projection, glm::vec2(state.Jitter.z, state.Jitter.w));
        }
    }
    glm::mat4 RenderFrame::SceneProjection() const
    {
        auto projection = DeviceProjection(View.Scene.sceneCamera.camera.GetProjectionMatrix(),
                                           GetDevice()->GetCoordinateConventions());
        if (TemporalActive && (View.TemporalJitter || View.EffectiveAA == AntiAliasing::TAA))
            projection = JitterProjection(projection, 2.f * Output.GetJitter() / glm::vec2(View.Viewport));
        return projection;
    }
    Camera RenderFrame::SceneCamera() const
    {
        auto camera = View.Scene.sceneCamera.camera;
        if (TemporalActive && (View.TemporalJitter || View.EffectiveAA == AntiAliasing::TAA))
        {
            // SpriteBatch/skybox apply the device conversion themselves. Conjugate its Y sign here.
            auto offset = 2.f * Output.GetJitter() / glm::vec2(View.Viewport);
            if (GetDevice()->GetCoordinateConventions().ClipY == RenderHardware::ClipYDirection::Down)
                offset.y = -offset.y;
            camera.SetProjectionMatirx(JitterProjection(camera.GetProjectionMatrix(), offset));
        }
        return camera;
    }
    namespace
    {
        using namespace RenderHardware;
        const char* FullscreenVertex = R"(#version 450
void main() { vec2 p=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2); gl_Position=vec4(p*2-1,0,1); }
)";
        struct CameraData
        {
            glm::mat4 InverseCurrent, Previous;
            glm::vec4 CameraPosition, JitterSize;
        };
        const char* CameraFragment = R"(#version 450
layout(set=0,binding=0,std140) uniform CameraData {
    mat4 inverseCurrent; mat4 previous; vec4 cameraPosition; vec4 jitterSize;
} u;
layout(set=0,binding=1) uniform sampler2D sceneDepth;
layout(location=0) out vec2 velocity;
void main() {
    ivec2 pixel=ivec2(gl_FragCoord.xy);
    vec2 currentNDC=gl_FragCoord.xy/u.jitterSize.zw*2-1-u.jitterSize.xy;
    float depth=texelFetch(sceneDepth,pixel,0).r;
    vec4 world=u.inverseCurrent*vec4(currentNDC,depth,1);
    // A point at infinity removes camera translation, retaining rotation for sky pixels.
    if(depth>=1.0) world=vec4(world.xyz-u.cameraPosition.xyz*world.w,0);
    vec4 old=u.previous*world;
    velocity=abs(old.w)>1e-8 ? (old.xy/old.w-currentNDC)*.5 : vec2(0);
}
)";
        std::string ObjectVertex(bool skinned, bool instanced, bool bindless = false)
        {
            std::string source = R"(#version 450
#include <Kans3D/Engine.glsl>
#include <Kans3D/VertexInput.glsl>
layout(set=0,binding=15,std140) uniform PreviousObject { mat4 transform; vec4 deformed; } previousObject;
layout(location=0) out vec4 currentClip;
layout(location=1) out vec4 previousClip;
layout(location=2) out vec2 uv;
layout(location=3) out vec4 color;
invariant gl_Position;
)";
            if (instanced)
                source += "layout(location=8) in mat4 kans_Transform;\n"
                          "layout(location=12) in mat4 kans_PreviousTransform;\n";
            if (bindless)
                source += "layout(location=5) in uint materialIndex;\n"
                          "layout(location=5) flat out uint kans_MaterialIndex;\n";
            if (!skinned && !instanced)
                source += "layout(location=8) in vec3 priorPosition;\n";
            if (skinned)
            {
                source += R"(
layout(location=8) in vec3 restPosition;
layout(location=5) in uvec4 kans_Joints;
layout(location=6) in vec4 kans_Weights;
layout(set=2,binding=0,std430) readonly buffer Palette { mat4 kans_Palette[]; };
layout(set=2,binding=1,std430) readonly buffer Deltas { uint kans_Deltas[]; };
layout(set=2,binding=2,std430) readonly buffer PreviousPalette { mat4 kans_PreviousPalette[]; };
)";
                source += SkinningMorphVectorGLSL;
                source += R"(
vec3 currentPosition() { vec3 p=a_Position;
)";
                source += SkinningEvaluationGLSL();
                source += "return kans_DeformedPosition; }\nvec3 previousPosition() { vec3 p=a_Position;\n";
                auto previous = SkinningEvaluationGLSL();
                for (size_t at = 0; (at = previous.find("kans_Palette", at)) != std::string::npos;)
                {
                    previous.replace(at, 12, "kans_PreviousPalette");
                    at += 20;
                }
                source += previous;
                source += "return kans_DeformedPosition; }\n";
            }
            source += "void main() { vec3 position=" +
                      std::string(skinned ? "(previousObject.deformed.x!=0 ? currentPosition() : restPosition)" :
                                            "a_Position") +
                      ";\n";
            source += instanced ? "vec3 world=vec3(kans_Transform*vec4(position,1));\n" :
                                  "vec3 world=vec3(u_Object.Transform*vec4(position,1));\n";
            source += R"(
    gl_Position=u_Frame.ViewProjection*vec4(world,1);
    currentClip=u_Frame.ViewProjectionNoJitter*vec4(world,1);
)";
            source += std::string("    previousClip=u_Frame.PreviousViewProjectionNoJitter*") +
                      (instanced ? "kans_PreviousTransform" : "previousObject.transform") + "*vec4(" +
                      std::string(skinned   ? "(previousObject.deformed.y!=0 ? previousPosition() : restPosition)" :
                                  instanced ? "a_Position" :
                                              "priorPosition") +
                      ",1);\n";
            if (bindless)
                source += "kans_MaterialIndex=materialIndex;\n";
            source += "uv=a_UV; color=a_Color; }\n";
            return source;
        }
        std::string ObjectFragment(bool standard)
        {
            std::string source = "#version 450\n";
            if (standard)
                source += "#define KANS_STANDARD_ALPHA_ONLY\n#include <Kans3D/StandardMaterial.glsl>\n";
            source += R"(
#include <Kans3D/Alpha.glsl>
layout(location=0) in vec4 currentClip;
layout(location=1) in vec4 previousClip;
layout(location=2) in vec2 uv;
layout(location=3) in vec4 color;
layout(location=0) out vec2 velocity;
void main() {
)";
            if (standard)
                source += R"(
    KansAlphaClip(KANS_STANDARD_PARAMETERS.BaseColor.a *
                  mix(1.0,color.a,KANS_STANDARD_PARAMETERS.VertexColorStrength) *
                  texture(BaseColorMap,uv*KANS_STANDARD_PARAMETERS.UVTiling+KANS_STANDARD_PARAMETERS.UVOffset).a);
)";
            source += "velocity=(previousClip.xy/previousClip.w-currentClip.xy/currentClip.w)*.5; }\n";
            return source;
        }
        Handle<Shader> BindlessVelocityProgram(Device& device)
        {
            const auto& product = []() -> const ShaderResult& {
                static const auto source = Shaders::VelocityBindless();
                if (auto library = GetShaderLibrary())
                    return LookupCachedShader(*library, ShaderSourceKey(ShaderOperation::Bindless, source.Vertex, source.Fragment),
                                              "Bindless velocity", false);
#ifdef KANS_COOKED_PLAYER
                throw std::logic_error("A shader library is required");
#else
                static const auto compiled = CompileBindlessStandardShader("Bindless velocity", source.Vertex, source.Fragment);
                return compiled;
#endif
            }();
            if (const auto* error = std::get_if<AssetError>(&product))
                throw std::runtime_error(error->Message);
            static std::mutex                                     mutex;
            static std::map<const Device*, std::weak_ptr<Shader>> programs;
            const std::lock_guard<std::mutex>                     lock(mutex);
            auto&                                                 cached = programs[&device];
            if (auto program = cached.lock())
                return program;
            auto program = device.CreateShader(std::get<ShaderData>(product));
            cached       = program;
            return program;
        }
        void PrepareResources(TemporalState& state, Device& device)
        {
            if (state.FullscreenLayout)
                return;
            state.FullscreenLayout = device.CreateBindGroupLayout(
                {0, {{0, BindingType::UniformBuffer}, {1, BindingType::CombinedTextureSampler}}});
            state.ObjectLayout        = device.CreateBindGroupLayout({0,
                                                                      {{0, BindingType::UniformBuffer},
                                                                       {1, BindingType::UniformBuffer},
                                                                       {2, BindingType::CombinedTextureSampler},
                                                                       {3, BindingType::CombinedTextureSampler},
                                                                       {4, BindingType::CombinedTextureSampler},
                                                                       {15, BindingType::UniformBuffer}}});
            state.SkinLayout          = device.CreateBindGroupLayout({2,
                                                                      {{0, BindingType::ReadOnlyStorageBuffer},
                                                                       {1, BindingType::ReadOnlyStorageBuffer},
                                                                       {2, BindingType::ReadOnlyStorageBuffer}}});
            state.EmptyMaterialLayout = device.CreateBindGroupLayout({1, {}});
            SamplerDesc sampler;
            sampler.Min = sampler.Mag = sampler.Mip = Filter::Nearest;
            sampler.U = sampler.V = sampler.W = AddressMode::ClampToEdge;
            sampler.MaxLod                    = 0;
            state.PointSampler                = device.CreateSampler(sampler);
        }
        void Order(RenderGraph& graph, GraphPass pass)
        {
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        }
        void Fullscreen(RenderFrame&                           frame,
                        RenderGraph&                           graph,
                        const char*                            name,
                        const char*                            fragment,
                        const void*                            data,
                        size_t                                 bytes,
                        const Handle<RenderHardware::Texture>& input,
                        const Handle<RenderHardware::Texture>& output,
                        std::vector<GraphUse>                  uses)
        {
            auto  device = frame.GetDevice();
            auto& state  = frame.Output.GetTemporalState();
            PrepareResources(state, *device);
            if (!frame.UniformStorage)
                frame.UniformStorage = frame.Services.AcquireFrameUniforms();
            const auto storage = frame.UniformStorage;
            const auto upload  = storage->Allocate(*device, bytes);
            upload.Buffer->Write(upload.Offset, data, bytes);
            PipelineDesc pipeline;
            pipeline.Program         = frame.Services.GetInternalProgram(name, FullscreenVertex, fragment);
            pipeline.GroupLayouts    = {state.FullscreenLayout};
            pipeline.ColorFormats    = {output->GetDesc().PixelFormat};
            pipeline.Rasterizer.Cull = CullMode::None;
            pipeline.Blends.resize(1);
            auto gpuPipeline = frame.Services.CachedPipeline(pipeline);
            auto group       = storage->Group(
                *device,
                {state.FullscreenLayout,
                 {{0, upload.Buffer, upload.Offset, bytes}, {1, {}, 0, 0, input, state.PointSampler}}});
            Order(graph,
                  graph.AddPass(
                      name,
                      std::move(uses),
                      [gpuPipeline, group, output, storage](auto& c) {
                          c.Commands.Retain(storage);
                          RenderingDesc target;
                          target.Colors.push_back({output, {}, LoadOp::Discard});
                          c.Commands.BeginRendering(target);
                          c.Commands.SetViewport(
                              {0, 0, float(output->GetDesc().Width), float(output->GetDesc().Height)});
                          c.Commands.SetScissor({0, 0, output->GetDesc().Width, output->GetDesc().Height});
                          c.Commands.BindPipeline(gpuPipeline);
                          c.Commands.BindGroup(group);
                          c.Commands.Draw(3);
                          c.Commands.EndRendering();
                      },
                      false,
                      GraphPassKind::Graphics,
                      RenderGraph::Recording::Parallel));
        }
        bool SamePalette(const std::vector<glm::mat4>& a, const std::vector<glm::mat4>& b)
        {
            return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
        }
    } // namespace
    void RenderFrame::BuildVelocity(RenderGraph& graph, VelocityPass pass)
    {
        KANS_PROFILE_SCOPE("Record velocity pass");
        using namespace RenderHardware;
        const bool   drawStatic = pass == VelocityPass::Uncovered;
        const auto&  surfaces   = pass == VelocityPass::Prepass ? PrepassDraws : VelocitySurfaceDraws;
        if (drawStatic && std::none_of(View.MaterialOrder.begin(), View.MaterialOrder.end(), [&](const auto& item) {
                return !item.Text && !item.UI && !item.AlwaysOnTop && !IsTransparentMaterial(item.Render.AlphaMode) &&
                       surfaces.Get(item.DrawIndex) && !PrepassDraws.Get(item.DrawIndex);
            }))
            return;
        const auto batches = MaterialBatches(View, &surfaces, true, drawStatic);
        if (drawStatic && batches->Ordered.Groups.empty())
            return;
        if (!drawStatic)
        {
            Output.EnsureSampledDepth();
            Output.EnsureVelocity();
        }
        auto& state  = Output.GetTemporalState();
        auto  device = GetDevice();
        PrepareResources(state, *device);
        const auto velocity = graph.ImportTexture("SceneVelocity", Output.GetVelocity());
        const auto depth    = graph.ImportTexture("SceneDepthStencil", Output.GetDepth());
        if (!drawStatic)
        {
            graph.ExportTexture(velocity);
            const CameraData camera {glm::inverse(state.Current),
                                     state.Previous,
                                     glm::inverse(View.Scene.sceneCamera.viewMatrix)[3],
                                     glm::vec4(state.Jitter.z, state.Jitter.w, View.Viewport.x, View.Viewport.y)};
            Fullscreen(*this,
                       graph,
                       "Camera velocity",
                       Shaders::TemporalView().Fragment.c_str(),
                       &camera,
                       sizeof(camera),
                       Output.GetDepth(),
                       Output.GetVelocity(),
                       {{depth, GraphAccess::SampledRead}, {velocity, GraphAccess::ColorWrite}});
        }
        const char* passName = drawStatic ? "Object velocity (post-opaque)" : "Object velocity";
        auto importVelocityBuffer = [&](const char* name, const Handle<RenderHardware::Buffer>& buffer) {
            return graph.ImportBuffer(buffer ? std::string(name) : std::string(name) + " in pass " + passName, buffer);
        };
        const auto    recordStart = RenderClockMilliseconds();
        PreparedGraphicsCommands preparedCommands;
        auto*                    commands = &preparedCommands;
        RenderingDesc target;
        target.Colors.push_back({Output.GetVelocity(), {}, LoadOp::Load});
        target.Depth.Target  = Output.GetDepth();
        target.Depth.Load    = LoadOp::Load;
        bool       rendering = false;
        const auto begin     = [&] {
            if (rendering)
                return;
            commands->BeginRendering(target);
            commands->SetViewport({0, 0, float(View.Viewport.x), float(View.Viewport.y)});
            commands->SetScissor({0, 0, View.Viewport.x, View.Viewport.y});
            rendering = true;
        };
        const auto alignment  = device->GetBufferBindingAlignment(BindingType::UniformBuffer);
        const auto align      = [alignment](size_t n) { return (n + alignment - 1) / alignment * alignment; };
        const auto frameBytes = align(sizeof(EngineFrameUniforms)), objectBytes = align(sizeof(EngineObjectUniforms));
        struct PreviousObject
        {
            glm::mat4 Transform;
            glm::vec4 Deformed;
        };
        struct MotionMatrices
        {
            glm::mat4 Current, Previous;
        };
        static_assert(sizeof(MotionMatrices) == sizeof(InstanceMatrices), "Velocity instance vertex layout");
        size_t                      drawsRecorded = 0;
        std::vector<MotionMatrices> motionMatrices;
        std::vector<InstanceMatrices> spriteMatrices;
        std::vector<GraphUse> uses;
        std::vector<size_t>         useIndices;
        const auto                  use = [&](GraphUse added) {
            if (added.Texture >= useIndices.size())
                useIndices.resize(size_t(added.Texture) + 1, SIZE_MAX);
            auto& index = useIndices[added.Texture];
            if (index == SIZE_MAX)
            {
                index = uses.size();
                uses.push_back(added);
                return;
            }
            auto& existing = uses[index];
            if (existing.Access != added.Access)
            {
                const auto storage = [](GraphAccess access) {
                    return access == GraphAccess::StorageRead || access == GraphAccess::StorageWrite ||
                           access == GraphAccess::StorageReadWrite;
                };
                if (storage(existing.Access) && storage(added.Access))
                    existing.Access = GraphAccess::StorageReadWrite;
                else
                    throw std::invalid_argument("Object velocity: incompatible resource accesses");
            }
        };
        use({velocity, GraphAccess::ColorReadWrite});
        use({depth, GraphAccess::DepthReadWrite});
        EngineFrameUniforms   frame;
        frame.ViewProjection = state.Current;
        frame.Projection     = DeviceProjection(state.Projection, device->GetCoordinateConventions());
        ApplyTemporalUniforms(frame);
        const auto frameUpload = AllocateUniforms(*commands, frameBytes);
        frameUpload.Buffer->Write(frameUpload.Offset, &frame, sizeof(frame));
        use({importVelocityBuffer("Velocity frame uniforms", frameUpload.Buffer), GraphAccess::UniformRead});
        const auto environment = GetMaterialEnvironment();
        const auto sampler     = Services.GetMaterialEnvironmentSampler();
        struct PooledMotion
        {
            MotionMatrices Matrices;
            uint32_t       Material;
        };
        struct MotionCommand
        {
            uint32_t IndexCount, InstanceCount, FirstIndex;
            int32_t  VertexOffset;
            uint32_t FirstInstance, SubmissionCount;
        };
        static_assert(sizeof(MotionCommand) == 24 && offsetof(MotionCommand, SubmissionCount) == 20);
        const auto capabilities = device->GetIndirectCapabilities();
        const auto bufferLimit  = device->GetBufferLimits().MaxBufferBytes;
        const bool poolVelocity = capabilities.DrawCount && capabilities.MultiDraw && capabilities.FirstInstance &&
                                  capabilities.MaxDrawCount > 1 &&
                                  View.Draws.size() <= bufferLimit / sizeof(PooledMotion) &&
                                  View.Draws.size() <= bufferLimit / sizeof(MotionCommand);
        std::vector<PooledMotion>                   pooledMotion;
        std::vector<MotionCommand>                  motionCommands;
        Handle<RenderHardware::Buffer>              motionArgs, motionVertices;
        std::shared_ptr<StaticGeometry>             pendingGeometry;
        const GpuShader*                            pendingShader = nullptr;
        Handle<BindGroup>                           pendingMaterial;
        glm::vec4                                   pendingRender {0};
        uint64_t                                    indirectTriangles = 0;
        bool                                        pendingBindless   = false;
        size_t                                      firstCommand      = 0;
        std::unordered_set<const StaticGeometry*>   retainedGeometry;
        std::unordered_set<const BindlessMaterial*> trackedMaterials;

        bool       environmentImported = false;
        const auto bindObject = [&](const UniformRange& uniform) {
            commands->BindGroup(
                UniformStorage->Group(*device,
                                      {state.ObjectLayout,
                                       {{0, frameUpload.Buffer, 0, sizeof(frame)},
                                        {1, uniform.Buffer, 0, sizeof(EngineObjectUniforms)},
                                        {2, {}, 0, 0, environment[0], sampler},
                                        {3, {}, 0, 0, environment[1], sampler},
                                        {4, {}, 0, 0, environment[2], sampler},
                                        {15, uniform.Buffer, 0, sizeof(PreviousObject)}}}),
                {uint32_t(frameUpload.Offset), uint32_t(uniform.Offset), uint32_t(uniform.Offset + objectBytes)});
            use({importVelocityBuffer("Velocity object uniforms", uniform.Buffer), GraphAccess::UniformRead});
            if (!environmentImported)
            {
                for (const auto& image : environment)
                    use({graph.ImportTexture("Velocity engine input", image), GraphAccess::SampledRead});
                environmentImported = true;
            }
        };
        std::array<Handle<Shader>, 8>                                                classicPrograms;
        Handle<Shader> bindlessVelocity;
        Handle<Pipeline>                                                             lastPipeline;
        std::vector<VertexBinding>                                                   lastBindings;
        std::vector<VertexAttribute>                                                 lastAttributes;
        std::tuple<const BindGroupLayout*, bool, bool, bool, bool, bool, bool, bool, bool> lastState {};
        const auto bindPipeline = [&](const GpuMesh&             mesh,
                                      const GpuShader&           shader,
                                      const MaterialRenderState& render,
                                      bool                       standard,
                                      bool                       skinned,
                                      bool                       instanced,
                                      bool                       wireframe,
                                      bool                       pooled,
                                      bool                       bindless) {
            const auto layout        = bindless ? Assets()->GetBindlessMaterialLayout() :
                                       standard ? shader.MaterialLayout :
                                                  state.EmptyMaterialLayout;
            // Generated surfaces use the same vertex positions for camera depth and motion.
            // Reuse their actual coverage, including procedural discard and dither, without
            // re-evaluating the material against the velocity pass's reduced descriptor set.
            const bool surfaceDepth = !standard && shader.Source() && shader.Source()->HasSurface;
            const auto pipelineState = std::make_tuple(
                layout.get(), standard, skinned, instanced, wireframe, pooled, bindless, render.DoubleSided, surfaceDepth);
            const auto sameBinding = [](const auto& a, const auto& b) {
                return a.Slot == b.Slot && a.Stride == b.Stride && a.PerInstance == b.PerInstance;
            };
            const auto sameAttribute = [](const auto& a, const auto& b) {
                return a.Location == b.Location && a.BufferSlot == b.BufferSlot && a.Offset == b.Offset &&
                       a.Type == b.Type;
            };
            if (lastPipeline && lastState == pipelineState &&
                std::equal(lastBindings.begin(),
                           lastBindings.end(),
                           mesh.VertexBindings.begin(),
                           mesh.VertexBindings.end(),
                           sameBinding) &&
                std::equal(lastAttributes.begin(),
                           lastAttributes.end(),
                           mesh.Attributes.begin(),
                           mesh.Attributes.end(),
                           sameAttribute))
            {
                commands->BindPipeline(lastPipeline);
                return;
            }
            PipelineDesc pipeline;
            if (bindless)
            {
                if (!bindlessVelocity)
                    bindlessVelocity = BindlessVelocityProgram(*device);
                pipeline.Program = bindlessVelocity;
            }
            else
            {
                auto& program = classicPrograms[4 * skinned + 2 * instanced + standard];
                if (!program)
                {
                    program = Shaders::Object(4 * skinned + 2 * instanced + standard).Program(Services);
                }
                pipeline.Program = program;
            }
            pipeline.GroupLayouts = {state.ObjectLayout, layout};
            if (skinned)
                pipeline.GroupLayouts.push_back(state.SkinLayout);
            pipeline.VertexBindings = mesh.VertexBindings;
            pipeline.Attributes     = mesh.Attributes;
            static_assert(sizeof(PooledMotion) == sizeof(InstanceMatrices) + sizeof(uint32_t));
            static_assert(offsetof(PooledMotion, Material) == sizeof(InstanceMatrices));
            ConfigureVelocityGeometry(pipeline, skinned, instanced, pooled, bindless);
            ConfigureVelocity(
                pipeline, surfaceDepth, render.DoubleSided, wireframe, Output.GetDepth()->GetDesc().PixelFormat);
            lastPipeline   = Services.CachedPipeline(pipeline);
            lastState      = pipelineState;
            lastBindings   = mesh.VertexBindings;
            lastAttributes = mesh.Attributes;
            commands->BindPipeline(lastPipeline);
        };
        const auto flush = [&] {
            if (!pendingGeometry)
                return;
            if (!motionArgs)
            {
                motionArgs     = UniformStorage->AcquireBuffer(*device,
                                                               {View.Draws.size() * sizeof(MotionCommand),
                                                                BufferUsage::Indirect,
                                                                MemoryUsage::Upload,
                                                                "Velocity indirect arguments"});
                motionVertices = UniformStorage->AcquireBuffer(*device,
                                                               {View.Draws.size() * sizeof(PooledMotion),
                                                                BufferUsage::Vertex,
                                                                MemoryUsage::Upload,
                                                                "Velocity motion instances"});
                use({importVelocityBuffer("Velocity indirect arguments", motionArgs), GraphAccess::IndirectRead});
                use({importVelocityBuffer("Velocity motion instances", motionVertices), GraphAccess::VertexRead});
            }
            begin();
            static const GpuMesh canonicalMesh;
            MaterialRenderState  render;
            render.DoubleSided = pendingRender.z != 0;
            bindPipeline(canonicalMesh, *pendingShader, render, true, false, true, false, true, pendingBindless);
            const auto           uniform = AllocateUniforms(*commands, objectBytes + sizeof(PreviousObject));
            EngineObjectUniforms objectUniforms;
            objectUniforms.MaterialRender = pendingRender;
            uniform.Buffer->Write(uniform.Offset, &objectUniforms, sizeof(objectUniforms));
            const PreviousObject previousUniforms {glm::mat4(1), glm::vec4(0)};
            uniform.Buffer->Write(uniform.Offset + objectBytes, &previousUniforms, sizeof(previousUniforms));
            bindObject(uniform);
            commands->BindGroup(pendingMaterial);
            commands->BindVertexBuffers({{0, pendingGeometry->Vertices, 0}, {3, motionVertices, 0}});
            commands->BindIndexBuffer(pendingGeometry->Indices, IndexType::Uint32);
            use({importVelocityBuffer("Velocity pooled vertices", pendingGeometry->Vertices), GraphAccess::VertexRead});
            use({importVelocityBuffer("Velocity pooled indices", pendingGeometry->Indices), GraphAccess::IndexRead});
            const auto count                             = uint32_t(motionCommands.size() - firstCommand);
            motionCommands[firstCommand].SubmissionCount = count;
            const auto offset                            = firstCommand * sizeof(MotionCommand);
            commands->DrawIndexedIndirectCount(motionArgs,
                                               offset,
                                               motionArgs,
                                               offset + offsetof(MotionCommand, SubmissionCount),
                                               count,
                                               sizeof(MotionCommand));
            pendingGeometry.reset();
            ++Stats.VelocityDrawCalls;
            ++drawsRecorded;
        };
        using VelocityObject = TemporalState::VelocityObject;
        if (DrawCache)
            state.DrawObjects.resize(View.Draws.size());
        else
            state.DrawObjects.clear();
        const auto trackObject = [&](size_t index, const GpuMesh* mesh, VelocityObject& anonymous) {
            const auto&     draw   = View.Draws[index];
            // A new frame can change a sprite's size and pivot without moving its entity.
            const auto& pose = draw.Sprite ? draw.Sprite->EntityTransform : draw.Transform;
            VelocityObject* object = &anonymous;
            bool            first  = true;
            if (draw.EntityID != UUID(0))
            {
                auto*                         slot    = DrawCache ? &state.DrawObjects[index] : nullptr;
                TemporalState::ObjectHistory* history = nullptr;
                const auto key = TemporalState::ObjectKey(draw);
                if (slot && slot->KeyInHistory && *slot->KeyInHistory == key)
                    history = slot->History;
                if (!history)
                {
                    const auto it = state.Objects.try_emplace(key).first;
                    history = &it->second;
                    if (slot)
                        *slot = {&it->first, history};
                }
                object = &history->Pending;
                first  = object->Current.LastSeen != state.Frame;
                const auto& completed = history->Completed;
                // Both velocity passes read the completed snapshot. Publish the stationary
                // draw's last-seen frame at the same commit point as a moving draw.
                if (slot && first &&
                    (history->StationaryFrame == state.Frame ||
                     (!mesh->Skin && !draw.Mesh.Stream && !state.Reset && completed.LastSeen + 1 == state.Frame &&
                      completed.Transform == pose && !completed.Deformed && completed.Palette.empty() &&
                      completed.Identity == (draw.HistoryIdentity ?
                                                 draw.HistoryIdentity :
                                                 World.TemporalIdentity(draw.EntityID, draw.InstanceRoot)) &&
                      completed.Geometry.lock() == mesh->GeometryIdentity())))
                {
                    if (history->StationaryFrame != state.Frame)
                    {
                        history->StationaryFrame = state.Frame;
                        StationaryVelocityObjects.push_back(history);
                    }
                    ++DrawPreparation.VelocityHistoryHits;
                    anonymous.Current.Transform = completed.Transform;
                    return &anonymous;
                }
                if (first)
                {
                    *object          = {};
                    object->Previous = &history->Completed;
                    VelocityObjects.push_back(history);
                }
            }
            auto& current = object->Current;
            if (first)
            {
                KANS_PROFILE_SCOPE("Update object velocity history");
                ++DrawPreparation.VelocityHistoryUpdates;
                current.Transform    = pose;
                current.LastSeen     = state.Frame;
                current.Identity     = draw.HistoryIdentity ? draw.HistoryIdentity :
                                                              World.TemporalIdentity(draw.EntityID, draw.InstanceRoot);
                // Retaining the completed buffer also keeps the dynamic upload pool from overwriting it.
                if (draw.Mesh.Stream)
                {
                    current.Geometry       = draw.Mesh.Stream;
                    current.StreamVertices = mesh->Vertices;
                }
                else
                    current.Geometry = mesh->GeometryIdentity();
                if (mesh->Skin)
                {
                    object->SkinPalette = Assets()->GetSkinningPalette(draw.SkinPose, mesh);
                    current.Deformed    = bool(object->SkinPalette);
                    current.Palette     = Assets()->GetSkinningPaletteData(draw.SkinPose, mesh);
                }
                if (const auto* history = object->Previous)
                {
                    object->Reset           = state.Reset || history->LastSeen + 1 != state.Frame ||
                                              history->Identity != current.Identity ||
                                              history->Geometry.lock() != current.Geometry.lock();
                    object->Moving =
                        !object->Reset &&
                        (history->StreamVertices != current.StreamVertices || history->Transform != current.Transform ||
                         !SamePalette(history->Palette, current.Palette) || history->Deformed != current.Deformed);
                    current.PreviousPalette = history->PreviousPalette;
                    current.CurrentPalette  = history->CurrentPalette;
                }
            }
            return object;
        };
        for (const auto& batch : batches->Ordered.Groups)
        {
            KANS_PROFILE_SCOPE("Prepare velocity batch resources and draw");
            const auto& item     = View.MaterialOrder[batch.First];
            const auto* surface  = surfaces.Get(item.DrawIndex);
            const auto& draw     = View.Draws[item.DrawIndex];
            if (draw.Sprite && View.Sorting.Get({draw.EntityID, draw.Sprite->Part}).Interaction)
                continue;
            const auto [mesh, bindings, shader] = [&] {
                KANS_PROFILE_SCOPE("Resolve velocity draw assets");
                return GetDrawAssets(View, item.DrawIndex, DrawPreparation.VelocityAssetHits);
            }();
            if (!draw.Ready || !mesh || draw.Section >= mesh->Sections.size() || !shader ||
                shader->Domain != ShaderDomain::Surface)
                continue;
            const bool     skinned   = bool(mesh->Skin);
            const bool     instanced = !batch.Rest.empty();
            VelocityObject anonymous;
            auto*          object   = trackObject(item.DrawIndex, mesh, anonymous);
            auto&          current  = object->Current;
            const auto& previous = object->Reset ? current : *object->Previous;
            motionMatrices.clear();
            if (instanced)
            {
                motionMatrices.reserve(batch.Count());
                if (object->Moving || drawStatic)
                    motionMatrices.push_back({current.Transform, previous.Transform});
                for (auto index : batch.Rest)
                {
                    VelocityObject otherAnonymous;
                    const auto*    other = trackObject(View.MaterialOrder[index].DrawIndex, mesh, otherAnonymous);
                    if (other->Moving || drawStatic)
                        motionMatrices.push_back(
                            {other->Current.Transform,
                             other->Reset ? other->Current.Transform : other->Previous->Transform});
                }
            }
            const auto upload = [&, mesh = mesh](Handle<RenderHardware::Buffer>& buffer,
                                                 const std::vector<glm::mat4>&   data) {
                flush();
                if (rendering)
                {
                    commands->EndRendering();
                    trackedMaterials.clear();
                    rendering = false;
                }
                const auto bytes    = data.size() * sizeof(glm::mat4);
                const auto joints   = draw.SkinPose && !draw.SkinPose->Palette.empty() ? draw.SkinPose->Palette.size() :
                                                                                         mesh->RestPaletteData.size();
                const auto capacity = std::max(
                    bytes,
                    (joints + (mesh->MorphTargets.empty() ? 0 : mesh->MorphTargets.size() + 1)) * sizeof(glm::mat4));
                if (!buffer || buffer->GetDesc().Bytes < capacity)
                    buffer = device->CreateBuffer(
                        {capacity, BufferUsage::Storage | BufferUsage::CopyDestination, MemoryUsage::DeviceLocal});
                // Queue-ordered transfer writes are safe with asynchronous frames too; no host overwrite.
                for (size_t offset = 0; offset < bytes; offset += 65536)
                    commands->UpdateBuffer(buffer,
                                           offset,
                                           reinterpret_cast<const uint8_t*>(data.data()) + offset,
                                           std::min(size_t(65536), bytes - offset));
                use({importVelocityBuffer("Velocity palette", buffer), GraphAccess::StorageReadWrite});
            };
            // Preserve a GPU copy from the first observed pose, even while the object is static.
            if (skinned && object->Previous && (object->Moving || object->Reset) && !object->UploadedPrevious)
            {
                upload(current.PreviousPalette, previous.Palette);
                object->UploadedPrevious = true;
            }
            if (instanced ? !motionMatrices.empty() : object->Moving || drawStatic)
            {
                const auto geometry =
                    poolVelocity && (!Clusters || !ClusterMeshes[item.DrawIndex]) && draw.GpuCull && bindings == draw.InstanceBindings && shader == draw.InstanceShader ?
                        GetCameraGeometry(item.DrawIndex, *mesh) :
                        nullptr;
                if (geometry)
                {
                    const auto*     bindless = surface->Bindless;
                    auto            material = bindless ? Assets()->GetBindlessMaterialGroup() : surface->Material;
                    const glm::vec4 render {float(item.Render.AlphaMode),
                                            bindless ? 0.0f : item.Render.AlphaCutoff,
                                            float(item.Render.DoubleSided),
                                            0};
                    if (!pendingGeometry || pendingGeometry->Indices != geometry->Indices || pendingShader != shader ||
                        pendingMaterial != material || pendingRender != render ||
                        motionCommands.size() - firstCommand == capabilities.MaxDrawCount)
                    {
                        flush();
                        pendingGeometry = geometry;
                        pendingShader   = shader;
                        pendingMaterial = material;
                        pendingRender   = render;
                        pendingBindless = bool(bindless);
                        firstCommand    = motionCommands.size();
                    }
                    if (retainedGeometry.insert(geometry.get()).second)
                        commands->Retain(geometry);
                    if (bindless && trackedMaterials.insert(bindless).second)
                    {
                        begin();
                        commands->Retain(CameraMaterials);
                        for (const auto& image : bindless->Images)
                        {
                            commands->UseBindlessTexture(image);
                            use({graph.ImportTexture("Velocity alpha input", image), GraphAccess::SampledRead});
                        }
                    }
                    if (!bindless)
                        for (const auto& image : surface->Images)
                            use({graph.ImportTexture("Velocity alpha input", image), GraphAccess::SampledRead});
                    if (!instanced)
                        motionMatrices.push_back({current.Transform, previous.Transform});
                    const auto section = mesh->IndexRange(draw.Section, draw.Lod);
                    motionCommands.push_back({section.IndexCount,
                                              uint32_t(motionMatrices.size()),
                                              geometry->FirstIndex + section.FirstIndex,
                                              geometry->VertexOffset,
                                              uint32_t(pooledMotion.size()),
                                              0});
                    indirectTriangles += uint64_t(section.IndexCount / 3) * motionMatrices.size();
                    for (const auto& motion : motionMatrices)
                        pooledMotion.push_back({motion, bindless ? bindless->Index : 0u});
                    continue;
                }
                flush();
                if (draw.Sprite && !skinned)
                {
                    // The quad has local Z=0. Its unused Z column, homogeneous
                    // row and two pick slots hold the previous plane's axes and origin.
                    auto instance = [&, mesh = mesh](size_t order) {
                        const auto     index = View.MaterialOrder[order].DrawIndex;
                        const auto&    part  = View.Draws[index];
                        VelocityObject scratch;
                        const auto*    tracked = order == batch.First ? object : trackObject(index, mesh, scratch);
                        auto           prior   = part.Transform;
                        if (tracked->Moving)
                            prior = tracked->Previous->Transform * glm::inverse(tracked->Current.Transform) * prior;
                        InstanceMatrices matrices {part.Transform, part.NormalMatrix()};
                        auto&            pose = matrices.Transform;
                        pose[2]               = prior[0];
                        for (int axis = 0; axis < 3; ++axis)
                            pose[axis].w = prior[1][axis];
                        pose[3].w                  = prior[3].x;
                        matrices.NormalMatrix[2].w = prior[3].y;
                        matrices.NormalMatrix[3].z = prior[3].z;
                        return matrices;
                    };
                    const auto first            = instance(batch.First);
                    auto motion = frame;
                    motion.Time                 = View.Time;
                    motion.DirectionalAmbient.w = View.Environment.SurfaceWetness;
                    motion.CameraPosition       = glm::vec4(View.Scene.sceneCamera.Position, 1);
                    const EngineObjectUniforms objectData {
                        first.Transform,
                        first.NormalMatrix,
                        {float(item.Render.AlphaMode), item.Render.AlphaCutoff, 1, -2}};
                    const auto uploadRange = AllocateUniforms(*commands, frameBytes + objectBytes);
                    uploadRange.Buffer->Write(uploadRange.Offset, &motion, sizeof(motion));
                    uploadRange.Buffer->Write(uploadRange.Offset + frameBytes, &objectData, sizeof(objectData));
                    MaterialPassData data;
                    data.ColorFormats   = {Format::RG16Float};
                    data.UniformStorage = UniformStorage;
                    data.Frame = data.Object = uploadRange.Buffer;
                    data.FrameOffset         = uploadRange.Offset;
                    data.ObjectOffset        = uploadRange.Offset + frameBytes;
                    data.MaterialGroup       = surface->Material;
                    data.MaterialParameters  = View.MaterialParameters;
                    data.Environment         = environment;
                    data.EnvironmentSampler  = sampler;
                    if (instanced)
                    {
                        data.Instances =
                            UploadInstanceMatrices(*UniformStorage, *device, batch, spriteMatrices, instance);
                        data.InstanceData   = &spriteMatrices;
                        data.InstanceRender = objectData.MaterialRender;
                    }
                    use({importVelocityBuffer("Sprite motion", uploadRange.Buffer), GraphAccess::UniformRead});
                    use({importVelocityBuffer("Sprite vertices", mesh->Vertices), GraphAccess::VertexRead});
                    use({importVelocityBuffer("Sprite indices", mesh->Indices), GraphAccess::IndexRead});
                    for (const auto& image : surface->Images)
                        use({graph.ImportTexture("Velocity alpha input", image), GraphAccess::SampledRead});
                    for (const auto& image : environment)
                        use({graph.ImportTexture("Velocity engine input", image), GraphAccess::SampledRead});
                    begin();
                    Complete &= RecordSpriteCoverage(*Assets(), *commands, *shader, *bindings, *mesh, data);
                    ++Stats.VelocityDrawCalls;
                    ++drawsRecorded;
                    continue;
                }
                const bool           standard = IsStandardShader(bindings->Shader);
                const auto           uniform  = AllocateUniforms(*commands, objectBytes + sizeof(PreviousObject));
                EngineObjectUniforms objectUniforms;
                objectUniforms.Transform      = current.Transform;
                objectUniforms.MaterialRender = {
                    float(item.Render.AlphaMode), item.Render.AlphaCutoff, float(item.Render.DoubleSided), 0};
                uniform.Buffer->Write(uniform.Offset, &objectUniforms, sizeof(objectUniforms));
                const PreviousObject previousUniforms {previous.Transform,
                                                       {float(current.Deformed), float(previous.Deformed), 0, 0}};
                uniform.Buffer->Write(uniform.Offset + objectBytes, &previousUniforms, sizeof(previousUniforms));
                Handle<BindGroup> skinGroup;
                if (skinned)
                {
                    if (rendering)
                    {
                        commands->EndRendering();
                        trackedMaterials.clear();
                        rendering = false;
                    }
                    // This frame's cache palette is what Main reads; bind it rather than uploading a duplicate.
                    // Only the rest pose (no cache buffer) needs its own upload.
                    auto palette = object->SkinPalette;
                    if (!palette)
                    {
                        if (!object->UploadedCurrent)
                        {
                            upload(current.CurrentPalette, current.Palette);
                            object->UploadedCurrent = true;
                        }
                        palette = current.CurrentPalette;
                    }
                    // A static object can use its current GPU pose on both sides of the reprojection.
                    const auto previousPalette = object->Moving ? current.PreviousPalette : palette;
                    use({importVelocityBuffer("Velocity current palette", palette), GraphAccess::StorageRead});
                    use({importVelocityBuffer("Velocity previous palette", previousPalette), GraphAccess::StorageRead});
                    auto deltas = mesh->MorphDeltas ? mesh->MorphDeltas : palette;
                    use({importVelocityBuffer("Velocity morph deltas", deltas), GraphAccess::StorageRead});
                    skinGroup = device->CreateBindGroup(
                        {state.SkinLayout,
                         {{0, palette, 0, current.Palette.size() * sizeof(glm::mat4)},
                          {1, deltas, 0, deltas->GetDesc().Bytes},
                          {2, previousPalette, 0, previous.Palette.size() * sizeof(glm::mat4)}}});
                }
                begin();
                bindPipeline(*mesh,
                             *shader,
                             item.Render,
                             standard,
                             skinned,
                             instanced,
                             draw.ViewMode == SceneViewMode::Wireframe,
                             false,
                             false);
                bindObject(uniform);
                if (standard)
                {
                    commands->BindGroup(surface->Material);
                    for (const auto& image : surface->Images)
                        use({graph.ImportTexture("Velocity alpha input", image), GraphAccess::SampledRead});
                }
                else
                    commands->BindGroup(UniformStorage->Group(*device, {state.EmptyMaterialLayout, {}}));
                if (!mesh->EnsureBuffers())
                    continue;
                const auto bindVertices = mesh->BindVertices ? mesh->BindVertices : mesh->Vertices;
                use({importVelocityBuffer("Velocity bind vertices", bindVertices), GraphAccess::VertexRead});
                if (skinned)
                {
                    commands->BindGroup(skinGroup);
                    use({importVelocityBuffer("Velocity vertices", mesh->Vertices), GraphAccess::VertexRead});
                    use({importVelocityBuffer("Velocity skin vertices", mesh->Skin), GraphAccess::VertexRead});
                    commands->BindVertexBuffers({{0, mesh->Vertices, 0}, {1, mesh->Skin, 0}, {2, bindVertices, 0}});
                }
                else if (!instanced)
                {
                    auto prior = previous.StreamVertices ? previous.StreamVertices : bindVertices;
                    if (prior != bindVertices)
                        use({importVelocityBuffer("Previous stream vertices", prior), GraphAccess::VertexRead});
                    commands->BindVertexBuffers({{0, bindVertices, 0}, {1, prior, 0}});
                }
                else
                    commands->BindVertexBuffers({{0, bindVertices, 0}});
                if (instanced)
                {
                    const auto bytes          = motionMatrices.size() * sizeof(MotionMatrices);
                    const auto instanceUpload = AllocateUniforms(*commands, bytes);
                    instanceUpload.Buffer->Write(instanceUpload.Offset, motionMatrices.data(), bytes);
                    // The same upload block can contain both uniform and vertex input.
                    commands->BindVertexBuffers({{3, instanceUpload.Buffer, instanceUpload.Offset}});
                }
                if (!instanced && Clusters && ClusterMeshes[item.DrawIndex])
                {
                    MaterialPassData data;
                    BindClusters(item.DrawIndex, data, true);
                    use({importVelocityBuffer("Velocity cluster indices", data.ClusterIndices), GraphAccess::IndexRead});
                    use({importVelocityBuffer("Velocity cluster draw", data.IndirectArguments), GraphAccess::IndirectRead});
                    commands->BindIndexBuffer(data.ClusterIndices, IndexType::Uint32);
                    commands->DrawIndexedIndirect(data.IndirectArguments, data.IndirectOffset,
                                                  data.IndirectCommands, data.IndirectStride);
                }
                else
                {
                    use({importVelocityBuffer("Velocity indices", mesh->Indices), GraphAccess::IndexRead});
                    commands->BindIndexBuffer(mesh->Indices, IndexType::Uint32);
                    const auto section = mesh->IndexRange(draw.Section, draw.Lod);
                    commands->DrawIndexed(
                        section.IndexCount, instanced ? uint32_t(motionMatrices.size()) : 1, section.FirstIndex);
                }
                ++Stats.VelocityDrawCalls;
                ++drawsRecorded;
            }
        }
        flush();
        if (motionArgs)
        {
            motionArgs->Write(0, motionCommands.data(), motionCommands.size() * sizeof(MotionCommand));
            motionVertices->Write(0, pooledMotion.data(), pooledMotion.size() * sizeof(PooledMotion));
        }
        if (rendering)
            commands->EndRendering();
        if (!drawStatic || drawsRecorded)
        {
            const auto recorded = std::move(preparedCommands)
                                      .AddPass(graph,
                                               passName,
                                               std::move(uses),
                                               RenderClockMilliseconds() - recordStart);
            graph.SetPassIndirectGeometry(recorded, indirectTriangles, pooledMotion.size());
            Order(graph, recorded);
        }
    }
    void RenderFrame::CommitVelocityHistory()
    {
        for (auto* history : StationaryVelocityObjects)
            history->Completed.LastSeen = history->StationaryFrame;
        StationaryVelocityObjects.clear();
        // Both passes read the same prior pose. Move this frame's CPU palette into history only once.
        for (auto* history : VelocityObjects)
        {
            history->Completed = std::move(history->Pending.Current);
            history->Pending   = {};
        }
        VelocityObjects.clear();
    }
    void RenderFrame::BuildDisplayDepth(RenderGraph& graph, RenderFrame& display)
    {
        using namespace RenderHardware;
        display.Output.EnsureSampledDepth();
        const auto      input = Output.GetDepth(), output = display.Output.GetDepth();
        const auto      src = graph.ImportTexture("Render depth", input);
        const auto      dst = graph.ImportTexture("SceneDepthStencil", output);
        const glm::vec4 mapping(glm::vec2(Output.GetSize()) / glm::vec2(display.Output.GetSize()), Output.GetJitter());
        auto            device = GetDevice();
        auto&           state  = display.Output.GetTemporalState();
        PrepareResources(state, *device);
        const auto layout  = state.FullscreenLayout;
        auto       uniform = device->CreateBuffer({sizeof(mapping), BufferUsage::Uniform, MemoryUsage::Upload});
        uniform->Write(0, &mapping, sizeof(mapping));
        auto group = device->CreateBindGroup(
            {layout, {{0, uniform, 0, sizeof(mapping)}, {1, {}, 0, 0, input, state.PointSampler}}});
        PipelineDesc pipeline;
        pipeline.Program                = Shaders::DisplayDepth().Program(Services);
        pipeline.GroupLayouts    = {layout};
        ConfigureDisplayDepth(pipeline, output->GetDesc().PixelFormat, false);
        auto gpu                                                           = Services.CachedPipeline(pipeline);
        Order(graph,
              graph.AddPass(
                  "Display depth (unjittered)",
                  {{src, GraphAccess::SampledRead}, {dst, GraphAccess::DepthWrite}},
                  [gpu, group, output](auto& c) {
                      RenderingDesc target;
                      target.Depth.Target = output;
                      target.Depth.Load   = LoadOp::Clear;
                      c.Commands.BeginRendering(target);
                      c.Commands.SetViewport({0, 0, float(output->GetDesc().Width), float(output->GetDesc().Height)});
                      c.Commands.SetScissor({0, 0, output->GetDesc().Width, output->GetDesc().Height});
                      c.Commands.BindPipeline(gpu);
                      c.Commands.BindGroup(group);
                      c.Commands.Draw(3);
                      c.Commands.EndRendering();
                  },
                  false,
                  GraphPassKind::Graphics,
                  RenderGraph::Recording::Parallel));
        // Scene materials only write stencil reference 1. Preserve it for legacy stencil outlines;
        // post-material custom stencil is independently rasterized at display size.
        if (std::none_of(View.Draws.begin(), View.Draws.end(), [](const auto& draw) {
                return draw.Stencil == ModelStencilMode::WriteReference;
            }))
            return;
        BindGroupDesc stencilGroup {layout,
                                    {{0, uniform, 0, sizeof(mapping)}, {1, {}, 0, 0, input, state.PointSampler}}};
        stencilGroup.Entries.back().Aspect      = TextureAspect::Stencil;
        stencilGroup.Entries.back().Subresource = TextureSubresource {};
        auto stencilBindings                    = device->CreateBindGroup(stencilGroup);
        pipeline.Program                        = Shaders::DisplayStencil().Program(Services);
        ConfigureDisplayDepth(pipeline, output->GetDesc().PixelFormat, true);
        auto stencilPipeline                                               = Services.CachedPipeline(pipeline);
        Order(graph,
              graph.AddPass(
                  "Display stencil (unjittered)",
                  {{src, GraphAccess::SampledRead}, {dst, GraphAccess::DepthReadWrite}},
                  [stencilPipeline, stencilBindings, output](auto& c) {
                      RenderingDesc target;
                      target.Depth.Target = output;
                      target.Depth.Load   = LoadOp::Load;
                      c.Commands.BeginRendering(target);
                      c.Commands.SetViewport({0, 0, float(output->GetDesc().Width), float(output->GetDesc().Height)});
                      c.Commands.SetScissor({0, 0, output->GetDesc().Width, output->GetDesc().Height});
                      c.Commands.BindPipeline(stencilPipeline);
                      c.Commands.BindGroup(stencilBindings);
                      c.Commands.Draw(3);
                      c.Commands.EndRendering();
                  },
                  false,
                  GraphPassKind::Graphics,
                  RenderGraph::Recording::Parallel));
    }
    void RenderFrame::BuildDebugBuffer(RenderGraph& graph)
    {
        using namespace RenderHardware;
        if (Samples > 1 || View.DebugBuffer == RenderView::DebugBuffer::None)
            return;
        const bool velocity = View.DebugBuffer == RenderView::DebugBuffer::Velocity;
        const bool bent = View.DebugBuffer == RenderView::DebugBuffer::BentNormals;
        const bool ao       = bent || View.DebugBuffer == RenderView::DebugBuffer::AmbientOcclusion;
        const bool source = View.DebugBuffer == RenderView::DebugBuffer::ReflectionSource;
        const bool ssr = source || View.DebugBuffer == RenderView::DebugBuffer::Reflections ||
                         View.DebugBuffer == RenderView::DebugBuffer::ReflectionHitMask;
        auto input = source && TraceReflections ? Output.GetTemporalState().ReflectionSource :
                     source && HasReflections() ? Output.GetTemporalState().ReflectionRaw :
                              ssr      ? Reflections :
                              ao       ? AmbientOcclusion :
                              velocity ? Output.GetVelocity() :
                                         Output.GetNormalRoughness();
        if (!input)
            return;
        const auto  src = graph.ImportTexture(velocity ? "SceneVelocity" : "SceneNormalRoughness", input);
        const auto  dst = graph.ImportTexture("SceneColor0", Output.GetColors()[0]);
        glm::vec4   size(View.Viewport.x, View.Viewport.y, 0, 0);
        size.w = bent && View.Environment.AmbientOcclusion.BentNormals ? 1 : 0;
        size.z = source && !TraceReflections                                    ? 2 :
                 View.DebugBuffer == RenderView::DebugBuffer::ReflectionHitMask ? 1 :
                                                                                  0;
        Fullscreen(*this,
                   graph,
                   ssr      ? "Debug SSR" :
                   ao       ? "Debug ambient occlusion" :
                   velocity ? "Debug velocity" :
                              "Debug normal roughness",
                   Shaders::TemporalView(ssr      ? 1 :
                                         ao       ? 2 :
                                         velocity ? 3 :
                                                    4)
                       .Fragment.c_str(),
                   &size,
                   sizeof(size),
                   input,
                   Output.GetColors()[0],
                   {{src, GraphAccess::SampledRead}, {dst, GraphAccess::ColorWrite}});
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::DisplayStencil {1, [](unsigned) -> Shaders::Source {
                                                       return {"FSR display stencil",
                                                               FullscreenVertex,
                                                               R"(#version 450
layout(set=0,binding=0,std140) uniform Mapping { vec4 scaleJitter; } u;
layout(set=0,binding=1) uniform usampler2D sceneStencil;
void main() {
    ivec2 p = ivec2(floor(gl_FragCoord.xy*u.scaleJitter.xy+u.scaleJitter.zw));
    if (texelFetch(sceneStencil,clamp(p,ivec2(0),textureSize(sceneStencil,0)-1),0).r != 1u) discard;
}
)"};
                                                   }};

    const Shaders::Family Shaders::DisplayDepth {1, [](unsigned) -> Shaders::Source {
                                                     return {"FSR display depth",
                                                             FullscreenVertex,
                                                             R"(#version 450
layout(set=0,binding=0,std140) uniform Mapping { vec4 scaleJitter; } u;
layout(set=0,binding=1) uniform sampler2D sceneDepth;
void main() {
    ivec2 p = ivec2(floor(gl_FragCoord.xy*u.scaleJitter.xy+u.scaleJitter.zw));
    gl_FragDepth = texelFetch(sceneDepth,clamp(p,ivec2(0),textureSize(sceneDepth,0)-1),0).r;
}
)"};
                                                 }};

    const Shaders::Family Shaders::Object {
        6,
        [](unsigned i) -> Shaders::Source {
            const bool skinned = i & 4, instanced = i & 2, standard = i & 1;
            return {skinned   ? (standard ? "Skinned Standard velocity" : "Skinned velocity") :
                    instanced ? (standard ? "Instanced Standard velocity" : "Instanced velocity") :
                                (standard ? "Standard velocity" : "Static velocity"),
                    ObjectVertex(skinned, instanced),
                    ObjectFragment(standard)};
        }};

    const Shaders::Family Shaders::TemporalView {5, [](unsigned i) -> Shaders::Source {
                                                     const char* fragment    = R"(#version 450
layout(set=0,binding=0,std140) uniform Settings { vec4 size; } u;
layout(set=0,binding=1) uniform sampler2D image;
layout(location=0) out vec4 color;
void main() {
    vec2 v=texelFetch(image,ivec2(gl_FragCoord.xy),0).rg;
    float hue=dot(v,v)>0 ? atan(v.y,v.x)/6.28318530718 : 0;
    vec3 rgb=clamp(abs(fract(hue+vec3(0,2.0/3.0,1.0/3.0))*6-3)-1,0,1);
    color=vec4(rgb*clamp(length(v)*32,0,1),1);
}
)";
                                                     const char* normals     = R"(#version 450
layout(set=0,binding=0,std140) uniform Settings { vec4 size; } u;
layout(set=0,binding=1) uniform sampler2D image;
layout(location=0) out vec4 color;
void main() {
    vec4 packed=texelFetch(image,ivec2(gl_FragCoord.xy),0);
    vec2 f=packed.rg*2-1;
    vec3 n=vec3(f,1-abs(f.x)-abs(f.y));
    float t=clamp(-n.z,0,1);
    n.xy+=mix(vec2(t),vec2(-t),greaterThanEqual(n.xy,vec2(0)));
    vec3 rgb=(packed.a==1 || packed.a==3) ? normalize(n)*.5+.5 : vec3(0);
    // Upper-right quarter displays the same pixels' perceptual roughness in grayscale.
    if(gl_FragCoord.x>u.size.x*.75 && gl_FragCoord.y<u.size.y*.25) rgb=vec3(packed.b);
    color=vec4(rgb,1);
}
)";
                                                     const char* occlusion   = R"(#version 450
layout(set=0,binding=0,std140) uniform Settings { vec4 size; } u;
layout(set=0,binding=1) uniform sampler2D image;
layout(location=0) out vec4 color;
void main() {
    vec4 ao=texture(image,gl_FragCoord.xy/u.size.xy);
    vec3 n=vec3(ao.ba,1-dot(abs(ao.ba),vec2(1)));
    n.xy-=sign(n.xy)*max(-n.z,0);
    color=vec4(u.size.w>0 ? (ao.g>0 ? normalize(n)*.5+.5 : vec3(0)) : vec3(ao.r),1);
}
)";
                                                     const char* reflections = R"(#version 450
layout(set=0,binding=0,std140) uniform Settings { vec4 size; } u;
layout(set=0,binding=1) uniform sampler2D image;
layout(location=0) out vec4 color;
void main() {
    vec4 v=texture(image,gl_FragCoord.xy/u.size.xy);
    vec3 rgb=u.size.z>1 ? (v.a>0 ? vec3(0,1,0) : vec3(0,0,1)) :
             u.size.z>0 ? vec3(v.a) : v.rgb;
    color=vec4(rgb,1);
}
)";
                                                     return {"Temporal view",
                                                             FullscreenVertex,
                                                             i == 0 ? CameraFragment :
                                                             i == 1 ? reflections :
                                                             i == 2 ? occlusion :
                                                             i == 3 ? fragment :
                                                                      normals};
                                                 }};

    const Shaders::Family Shaders::VelocityBindless {1, [](unsigned i) -> Shaders::Source {
                                                         return {"Bindless velocity",
                                                                 ObjectVertex(false, true, true),
                                                                 ObjectFragment(true),
                                                                 {},
                                                                 nullptr,
                                                                 false,
                                                                 false,
                                                                 true};
                                                     }};
#endif
} // namespace Kans
