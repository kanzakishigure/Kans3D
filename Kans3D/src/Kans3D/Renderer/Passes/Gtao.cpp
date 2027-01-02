#include "kspch.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Lighting/DynamicGI.h"
#include "Kans3D/Renderer/RayTracing/RayAO.h"
#include "Kans3D/Renderer/RayTracing/RayTracingScene.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Temporal.h"
namespace Kans
{
    void RenderFrame::BuildGtao(RenderGraph& graph)
    {
        using namespace RenderHardware;
        auto& state = Output.GetTemporalState();
        if (Samples != 1 || !View.Environment.AmbientOcclusion.Enabled ||
            (View.Environment.AmbientOcclusion.Method == AmbientOcclusionMethod::RayTraced &&
             View.Meshes.empty() && View.Draws.empty() && View.MaterialOrder.empty()))
        {
            state.AOValid = false;
            state.AOFiltered.reset();
            state.AORaw.reset();
            for (auto& image : state.AOHistory)
                image.reset();
            return;
        }
        auto       device   = GetDevice();
        auto       settings = View.Environment.AmbientOcclusion.Validated();
        const bool trace    = settings.Method == AmbientOcclusionMethod::RayTraced && View.Assets &&
                              RayTracingScene::Available(*device, World);
        if (!trace)
        {
            // Dormant RT controls must not invalidate screen-space history.
            settings.Method           = AmbientOcclusionMethod::ScreenSpace;
            settings.RayRadius        = GtaoSettings {}.RayRadius;
            settings.RayCount         = GtaoSettings {}.RayCount;
            settings.DenoiserStrength = GtaoSettings {}.DenoiserStrength;
        }
        const auto size   = settings.FullResolution ? View.Viewport : (View.Viewport + glm::uvec2(1)) / 2u;
        const auto format = settings.BentNormals ? Format::RGBA16Float : Format::RG16Float;
        if (settings.BentNormals != state.AOSettings.BentNormals)
        {
            state.AOLayout.reset();
            for (auto& pipeline : state.RayAO)
                pipeline.reset();
        }
        if (!state.AORaw || state.AORaw->GetDesc().PixelFormat != format || state.AORaw->GetDesc().Width != size.x ||
            state.AORaw->GetDesc().Height != size.y)
        {
            TextureDesc d;
            d.Width       = size.x;
            d.Height      = size.y;
            d.PixelFormat = format;
            d.Usage       = RenderHardware::TextureUsage::Sampled | RenderHardware::TextureUsage::Storage |
                            RenderHardware::TextureUsage::CopySource;
            auto                      raw = device->CreateTexture(d);
            decltype(state.AOHistory) history;
            for (auto& image : history)
                image = device->CreateTexture(d);
            state.AOFiltered.reset();
            state.AORaw = std::move(raw);
            std::swap(state.AOHistory, history);
            state.AOValid = false;
        }
        if (!state.AOSampler)
        {
            SamplerDesc sampler;
            sampler.U = sampler.V = AddressMode::ClampToEdge;
            sampler.Min = sampler.Mag = sampler.Mip = Filter::Nearest;
            sampler.MaxLod                          = 0;
            state.AOSampler                         = device->CreateSampler(sampler);
        }
        if (trace != state.AOTracing)
        {
            state.AOValid   = false;
            state.AOTracing = trace;
        }
        if (trace)
        {
            RayTracingStatistics stats;
            if (!DynamicGI.Grids && !TraceShadows && !TraceReflections)
                RayTracingScene::Declare(graph, World, View, Output, device, stats, true);
            auto       scene = World.RayTracing;
            if (View.RequireRayMaterials && !scene->MaterialHash())
                Complete = false;
            if (scene->MaterialsPublished(state.PendingAO, RayTracingScene::TraceKind::AO))
            {
                ++scene->m_Stats.AOMaterialResets;
                state.AOValid = false;
            }
            const bool alpha = bool(scene->MaterialGroup());
            if (alpha != state.AOAlpha)
            {
                for (auto& pipeline : state.RayAO)
                    pipeline.reset();
                state.AOAlpha = alpha;
            }
            if (!state.AOFiltered)
                state.AOFiltered = device->CreateTexture(state.AORaw->GetDesc());
            const auto jitter = glm::vec2(state.Jitter);
            // Probe interpolation already contains broad occlusion. Limit the extra
            // visibility loss to one cell of the finest active grid and give the
            // probe estimate and its contact-corrected estimate equal weight.
            float radius = settings.RayRadius;
            if (DynamicGI.Grids)
                for (const auto& grid : World.DynamicGI->Grids)
                    radius = std::min(radius, grid.Lattice.Spacing);
            const auto view = View.Scene.sceneCamera.viewMatrix;
            struct Params
            {
                glm::mat4 InverseProjection, View, InverseView, PreviousView;
                glm::vec4 Search, Temporal;
            } params {glm::inverse(SceneProjection()),
                      view,
                      glm::inverse(view),
                      state.AOPreviousView,
                      {radius, settings.RayCount, state.AOFrame % 4096, settings.DenoiserStrength},
                      {(state.AOPreviousJitter - jitter) / glm::vec2(View.Viewport),
                       state.AOValid && !state.Reset && settings == state.AOSettings ? 1.f : 0.f,
                       DynamicGI.Grids ? .5f : 1.f}};
            auto upload = AllocateUniforms(sizeof(params));
            upload.Buffer->Write(upload.Offset, &params, sizeof(params));
            auto previous = state.AOHistory[state.AOFrame % 2], current = state.AOHistory[(state.AOFrame + 1) % 2];
            auto depth = Output.GetDepth();
            for (unsigned i = 0; i < 3; ++i)
            {
                const char* name   = i == 0 ? "RTAO trace" : i == 1 ? "RTAO temporal" : "RTAO bilateral";
                auto        output = i == 0 ? state.AORaw : i == 1 ? current : state.AOFiltered;
                std::array<Handle<RenderHardware::Texture>, 5> inputs {depth,
                                                                       Output.GetNormalRoughness(),
                                                                       i == 2 ? current :
                                                                       i      ? state.AORaw :
                                                                                depth,
                                                                       i == 1 ? previous : depth,
                                                                       i == 1 ? Output.GetVelocity() : depth};
                std::vector<GraphUse>                          uses;
                uses.reserve(6);
                if (!i)
                    for (auto buffer : {scene->InstanceBuffer(), scene->GeometryBuffer()})
                        uses.emplace_back(graph.ImportBuffer(name, buffer), GraphAccess::StorageRead);
                for (size_t j = 0; j < inputs.size(); ++j)
                    if (!j || inputs[j] != depth)
                        uses.emplace_back(graph.ImportTexture(name, inputs[j]), GraphAccess::SampledRead);
                auto out = graph.ImportTexture(name, output);
                uses.emplace_back(out, GraphAccess::StorageWrite);
                graph.ExportTexture(out);

                auto& pipeline = state.RayAO[i];
                // Include the TLAS identity too. The generic uniform group key only
                // tracks buffers, samplers and textures.
                const void*      key[] = {"RTAO",
                                          pipeline ? pipeline->GetDesc().GroupLayouts.front().get() : nullptr,
                                          upload.Buffer.get(),
                                          reinterpret_cast<const void*>(upload.Offset),
                                          state.AOSampler.get(),
                                          output.get(),
                                          inputs[0].get(),
                                          inputs[1].get(),
                                          inputs[2].get(),
                                          inputs[3].get(),
                                          inputs[4].get(),
                                          i ? nullptr : scene->TopLevel().get(),
                                          i ? nullptr : scene->InstanceBuffer().get(),
                                          i ? nullptr : scene->GeometryBuffer().get()};
                std::string_view bytes(reinterpret_cast<const char*>(key), sizeof(key));
                auto             lease    = UniformStorage;
                auto             bindings = pipeline ? lease->FindGroup(bytes) : Handle<BindGroup> {};
                if (!bindings)
                {
                    BindGroupDesc       group;
                    BindGroupLayoutDesc layout;
                    auto                add = [&](BindGroupEntry entry, BindingType type) {
                        if (!pipeline)
                            layout.Entries.push_back({entry.Slot, type});
                        group.Entries.push_back(entry);
                    };
                    if (!i)
                    {
                        BindGroupEntry top {0};
                        top.Structure = scene->TopLevel();
                        add(top, BindingType::AccelerationStructure);
                        add({2, scene->InstanceBuffer()}, BindingType::ReadOnlyStorageBuffer);
                        add({3, scene->GeometryBuffer()}, BindingType::ReadOnlyStorageBuffer);
                    }
                    add({4, upload.Buffer, upload.Offset, sizeof(params)}, BindingType::UniformBuffer);
                    unsigned slot = 5;
                    for (auto image : inputs)
                        add({slot++, {}, 0, 0, image, state.AOSampler}, BindingType::CombinedTextureSampler);
                    add({10, {}, 0, 0, output}, BindingType::StorageTexture);
                    group.Entries.back().Subresource = TextureSubresource {};
                    if (!pipeline)
                    {
                        std::vector<Handle<BindGroupLayout>> layouts {device->CreateBindGroupLayout(layout)};
                        if (!i)
                        {
                            if (alpha)
                                layouts.push_back(View.Assets->GetBindlessMaterialLayout());
                            pipeline = RayTracingScene::Layout({{}, layouts, 0, name});
                        }
                        else
                        {
                            const auto& built = Shaders::RayAO(i - 1 + 2 * settings.BentNormals).Product();
                            if (auto error = std::get_if<AssetError>(&built))
                                throw std::runtime_error(error->Message);
                            pipeline = device->CreateComputePipeline(
                                {device->CreateShader(std::get<ShaderData>(built)), layouts, 0, name});
                        }
                    }
                    group.Layout = pipeline->GetDesc().GroupLayouts.front();
                    key[1]       = group.Layout.get();
                    bindings     = device->CreateBindGroup(group);
                    lease->CacheGroup(std::string(bytes), bindings);
                }
                auto rt =
                    i ? RayTracingScene::TraceState {} : scene->Trace(pipeline, RayTracingScene::TraceKind::AO, settings.BentNormals);
                if (!i)
                {
                    state.PendingAO = scene->ProvisionalMaterials(pipeline, RayTracingScene::TraceKind::AO, rt);
                    state.AOMaterials = state.PendingAO ? 0 : 1;
                }
                auto pass = graph.AddPass(name, GraphPassKind::Compute, std::move(uses), [=](RenderGraphContext& c) {
                    if (rt.Pipeline)
                        c.Commands.BindRayTracingPipeline(rt.Pipeline);
                    else
                        c.Commands.BindComputePipeline(pipeline);
                    c.Commands.Retain(lease);
                    c.Commands.BindGroup(bindings);
                    if (!i && alpha)
                    {
                        c.Commands.BindGroup(scene->MaterialGroup());
                        for (auto& image : scene->AlphaImages())
                            c.Commands.UseBindlessTexture(image);
                    }
                    if (rt.Table)
                        c.Commands.TraceRays(rt.Table, size.x, size.y);
                    else
                        c.Commands.Dispatch((size.x + 7) / 8, (size.y + 7) / 8);
                });
                if (pass)
                    graph.OrderAfter(pass, pass - 1);
            }
            AmbientOcclusion       = state.AOFiltered;
            state.AOSettings       = settings;
            state.AOValid          = true;
            state.AOPreviousView   = view;
            state.AOPreviousJitter = jitter;
            ++state.AOFrame;
            return;
        }
        state.AOFiltered.reset();
        if (!state.AOLayout)
        {
            state.AOLayout = device->CreateBindGroupLayout({0,
                                                            {{0, BindingType::UniformBuffer},
                                                             {1, BindingType::CombinedTextureSampler},
                                                             {2, BindingType::CombinedTextureSampler},
                                                             {3, BindingType::CombinedTextureSampler},
                                                             {4, BindingType::CombinedTextureSampler},
                                                             {5, BindingType::CombinedTextureSampler},
                                                             {6, BindingType::StorageTexture}}});
            for (unsigned i = 0; i < 2; ++i)
            {
                const auto& built = Shaders::Gtao(i + 2 * settings.BentNormals).Product();
                if (auto* error = std::get_if<AssetError>(&built))
                    throw std::runtime_error(error->Message);
                state.AOPipeline[i] = device->CreateComputePipeline(
                    {device->CreateShader(std::get<ShaderData>(built)), {state.AOLayout}, 0, "GTAO"});
            }
        }
        struct Parameters
        {
            glm::mat4 InverseProjection, View, InverseView, PreviousView;
            glm::vec4 Search, Shape, Temporal;
        };
        const bool taa   = View.EffectiveAA == AntiAliasing::TAA;
        const auto phase = GtaoSample(state.AOFrame, 0, 0, settings).x * settings.Slices / glm::pi<float>();
        Parameters p {glm::inverse(SceneProjection()),
                      View.Scene.sceneCamera.viewMatrix,
                      glm::inverse(View.Scene.sceneCamera.viewMatrix),
                      state.AOPreviousView,
                      {settings.Radius, settings.Slices, settings.Steps, 0},
                      {settings.Intensity, settings.Power, settings.Falloff, settings.Thickness},
                      {phase, !taa && state.AOValid && !state.Reset && settings == state.AOSettings ? 1.f : 0.f, 0, 0}};
        auto       uniform = device->CreateBuffer({sizeof(p), BufferUsage::Uniform, MemoryUsage::Upload});
        uniform->Write(0, &p, sizeof(p));
        auto previous = state.AOHistory[state.AOFrame % 2], result = state.AOHistory[(state.AOFrame + 1) % 2];
        AmbientOcclusion = result;
        const auto depth = Output.GetDepth(), normal = Output.GetNormalRoughness();
        // TAA accumulates AO as part of the final shading. Its velocity can be produced after Main.
        const auto velocity = taa ? depth : Output.GetVelocity();
        for (unsigned i = 0; i < 2; ++i)
        {
            const auto                                           output = i ? result : state.AORaw;
            std::vector<GraphUse>                                uses;
            const std::array<Handle<RenderHardware::Texture>, 5> inputs {
                depth, normal, state.AORaw, previous, velocity};
            // The horizon pipeline only reads depth and normals.
            auto bound = inputs;
            if (!i)
                bound[2] = bound[3] = bound[4] = depth;
            for (auto& image : bound)
            {
                auto id = graph.ImportTexture("GTAO input", image);
                if (std::none_of(uses.begin(), uses.end(), [&](auto u) { return u.Texture == id; }))
                    uses.push_back({id, GraphAccess::SampledRead});
            }
            const auto out = graph.ImportTexture(i ? "GTAO filtered" : "GTAO raw", output);
            uses.push_back({out, GraphAccess::StorageWrite});
            graph.ExportTexture(out);
            auto       layout   = state.AOLayout;
            auto       pipeline = state.AOPipeline[i];
            auto       sampler  = state.AOSampler;
            const auto pass     = graph.AddPass(i ? "GTAO depth-aware denoise and temporal" : "GTAO horizon search",
                                                uses,
                                                [uniform, bound, output, layout, pipeline, sampler, size](auto& c) {
                                                BindGroupDesc group;
                                                group.Layout = layout;
                                                group.Entries.push_back({0, uniform});
                                                for (unsigned j = 0; j < bound.size(); ++j)
                                                    group.Entries.push_back({j + 1, {}, 0, 0, bound[j], sampler});
                                                group.Entries.push_back({6, {}, 0, 0, output});
                                                group.Entries.back().Subresource = TextureSubresource {};
                                                c.Commands.BindComputePipeline(pipeline);
                                                c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                                                c.Commands.Dispatch((size.x + 7) / 8, (size.y + 7) / 8);
                                                });
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        }
        state.AOSettings     = settings;
        state.AOValid        = true;
        state.AOPreviousView = View.Scene.sceneCamera.viewMatrix;
        ++state.AOFrame;
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::RayAO {4, [](unsigned i) -> Shaders::Source {
                                              std::string source = "#version 460\n";
                                              if (i >= 2)
                                                  source += "#define BENT\n";
                                              source += RayAOShaders::Common;
                                              source += RayAOShaders::Pass[1 + i % 2];
                                              return {"Ray ambient occlusion", {}, {}, std::move(source)};
                                          }};

    const Shaders::Family Shaders::Gtao {
        4,
        [](unsigned i) -> Shaders::Source {
            const std::string common = std::string("#version 450\n") + (i >= 2 ? "#define BENT\n" : "") + R"(
layout(local_size_x=8,local_size_y=8) in;
layout(set=0,binding=0,std140) uniform Params {
    mat4 inverseProjection; mat4 view; mat4 inverseView; mat4 previousView;
    vec4 search; vec4 shape; vec4 temporal;
} p;
layout(set=0,binding=1) uniform sampler2D Depth;
layout(set=0,binding=2) uniform sampler2D Normal;
layout(set=0,binding=3) uniform sampler2D Raw;
layout(set=0,binding=4) uniform sampler2D History;
layout(set=0,binding=5) uniform sampler2D Velocity;
#ifdef BENT
#define AO_FORMAT rgba16f
#else
#define AO_FORMAT rg16f
#endif
layout(set=0,binding=6,AO_FORMAT) uniform writeonly image2D Result;
vec2 foldOct(vec2 v) { return (1-abs(v.yx))*mix(vec2(-1),vec2(1),greaterThanEqual(v,vec2(0))); }
vec2 encodeBent(vec3 v) {
    v/=max(dot(abs(v),vec3(1)),1e-7);
    return v.z<0 ? foldOct(v.xy) : v.xy;
}
vec3 unpackBent(vec2 v) {
    vec3 n=vec3(v,1-dot(abs(v),vec2(1)));
    if(n.z<0) n.xy=foldOct(n.xy);
    return normalize(n);
}
// Integral of (V cos(a) + T sin(a)) |sin(a)| from zero to a.
vec3 moment(float a,vec3 V,vec3 T) {
    float s=sin(a);
    return .5*sign(a)*(V*s*s+T*(a-s*cos(a)));
}
vec3 unproject(vec2 uv, float depth) {
    vec4 v=p.inverseProjection*vec4(uv*2-1,depth,1);
    return v.xyz/v.w;
}
vec3 position(vec2 uv) { return unproject(uv,textureLod(Depth,uv,0).r); }
vec3 decode(vec2 v) {
    vec2 f=v*2-1; vec3 n=vec3(f,1-abs(f.x)-abs(f.y));
    float t=clamp(-n.z,0,1); n.xy+=mix(vec2(t),vec2(-t),greaterThanEqual(n.xy,vec2(0)));
    return normalize(mat3(p.view)*normalize(n));
}
)";
            const std::array<std::string, 2> bodies {R"(
void main() {
    ivec2 id=ivec2(gl_GlobalInvocationID.xy), size=imageSize(Result);
    if(any(greaterThanEqual(id,size))) return;
    vec2 uv=(vec2(id)+.5)/vec2(size);
    vec4 packed=textureLod(Normal,uv,0);
    vec3 P=position(uv);
    if((packed.a!=1 && packed.a!=3) || textureLod(Depth,uv,0).r>=1) { imageStore(Result,id,vec4(1,0,0,0)); return; }
    vec3 N=decode(packed.rg), V=normalize(-P);
    float visibility=0;
    vec3 bent=N*p.search.y;
    vec2 texel=1.0/vec2(textureSize(Depth,0));
    // Radius in view-space metres, projected to UV. Perspective and orthographic projections both work.
    float centerDepth=textureLod(Depth,uv,0).r;
    float footprint=length(unproject(uv+vec2(texel.x,0),centerDepth)-P);
    float radiusPixels=min(p.search.x/max(footprint,1e-6),float(max(size.x,size.y))*2);
    for(int slice=0;slice<int(p.search.y);++slice) {
        float angle=3.14159265359*(float(slice)+p.temporal.x)/p.search.y;
        vec2 direction=vec2(cos(angle),sin(angle));
        vec3 D=normalize(unproject(uv+direction*texel,centerDepth)-P);
        vec3 axis=normalize(cross(D,V));
        vec3 T=normalize(cross(V,axis));
        vec3 projected=N-axis*dot(N,axis);
        float nLength=length(projected);
        float n=atan(dot(projected,T),dot(projected,V));
        float horizon[2];
        horizon[0]=cos(n+1.57079632679); horizon[1]=cos(n-1.57079632679);
        for(int side=0;side<2;++side) {
            float signSide=side==0?1.0:-1.0;
            float base=horizon[side];
            for(int step=0;step<int(p.search.z);++step) {
                float fraction=(float(step)+.5)/p.search.z;
                vec2 sampleUV=uv+signSide*direction*texel*max(1.0,fraction*fraction*radiusPixels);
                if(any(lessThan(sampleUV,vec2(0)))||any(greaterThan(sampleUV,vec2(1)))) continue;
                vec3 delta=position(sampleUV)-P;
                float distance=length(delta);
                float h=dot(delta,V)/max(distance,1e-6);
                float falloff=clamp((p.search.x-distance)/(p.search.x*p.shape.z),0,1);
                h=mix(base,h,falloff);
                // Samples below the current horizon relax it: thin foreground features do not become solid walls.
                horizon[side]=h>horizon[side]?h:mix(horizon[side],h,p.shape.w);
            }
        }
        // GTAO (Jimenez et al. 2016): analytic cosine-weighted visibility integral in the slice plane.
        float h1=n+clamp(acos(clamp(horizon[0],-1,1))-n,-1.57079632679,1.57079632679);
        float h2=n+clamp(-acos(clamp(horizon[1],-1,1))-n,-1.57079632679,1.57079632679);
#ifdef BENT
        // Subtract hidden sectors from the exact open hemisphere moment (pi*N).
        bent-=moment(n+1.57079632679,V,T)-moment(h1,V,T)
             +moment(h2,V,T)-moment(n-1.57079632679,V,T);
#endif
        visibility+=nLength*.25*((-cos(2*h1-n)+cos(n)+2*h1*sin(n))+(-cos(2*h2-n)+cos(n)+2*h2*sin(n)));
    }
    float ao=pow(clamp(1-p.shape.x*(1-visibility/p.search.y),0,1),p.shape.y);
    imageStore(Result,id,vec4(ao,-P.z,encodeBent(dot(bent,N)>0 ? bent : N)));
})",
                                                     R"(
void main() {
    ivec2 id=ivec2(gl_GlobalInvocationID.xy), size=imageSize(Result);
    if(any(greaterThanEqual(id,size))) return;
    vec2 uv=(vec2(id)+.5)/vec2(size);
    vec4 center=texelFetch(Raw,id,0);
    if(center.g<=0) { imageStore(Result,id,center); return; }
    vec3 bent=vec3(0), lower=vec3(1), upper=vec3(-1);
    float sum=0, weights=0, lo=1, hi=0;
    for(int y=-2;y<=2;++y) for(int x=-2;x<=2;++x) {
        ivec2 q=clamp(id+ivec2(x,y),ivec2(0),size-1);
        vec4 sampleAO=texelFetch(Raw,q,0);
        float w=exp(-float(x*x+y*y)*.25)*exp(-abs(sampleAO.g-center.g)/max(.01,center.g*.01))*float(sampleAO.g>0);
#ifdef BENT
        vec3 direction=unpackBent(sampleAO.ba);
        bent+=direction*w;
        if(w>.1) { lower=min(lower,direction); upper=max(upper,direction); }
#endif
        sum+=sampleAO.r*w; weights+=w;
        if(w>.1) { lo=min(lo,sampleAO.r); hi=max(hi,sampleAO.r); }
    }
    bent/=max(weights,1e-6);
    float ao=sum/max(weights,1e-6);
    if(p.temporal.y>0) {
        vec2 oldUV=uv+textureLod(Velocity,uv,0).rg;
        if(all(greaterThanEqual(oldUV,vec2(0))) && all(lessThanEqual(oldUV,vec2(1)))) {
            vec4 old=textureLod(History,oldUV,0);
            float expected=-(p.previousView*p.inverseView*vec4(position(uv),1)).z;
            if(old.g>0 && abs(old.g-expected)<max(.02,abs(expected)*.02))
            {
                ao=mix(ao,clamp(old.r,lo,hi),.85);
#ifdef BENT
                vec3 history=mat3(p.view)*transpose(mat3(p.previousView))*unpackBent(old.ba);
                bent=mix(bent,clamp(history,lower,upper),.85);
#endif
            }
        }
    }
    imageStore(Result,id,vec4(ao,center.g,encodeBent(bent)));
})"};
            return {i % 2 ? "GTAO denoise temporal" : "GTAO horizon search", {}, {}, common + bodies[i % 2]};
        }};
#endif

} // namespace Kans
