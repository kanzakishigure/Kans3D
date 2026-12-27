#include "kspch.h"
#include "Kans3D/Renderer/Passes/ToneMappingPass.h"
#include "Kans3D/Renderer/Shading/InternalShader.h"
#include "Kans3D/Renderer/Shading/ShaderFamily.h"
namespace Kans
{
    float ToneMappingPass::EffectiveExposure(float exposure)
    {
        // Physical camera exposure can be much smaller than the legacy scalar range.
        return std::isfinite(exposure) ? std::clamp(exposure, 1e-10f, 1e8f) : 0.8f;
    }
    void ToneMappingPass::Record(RenderHardware::Device&                                             device,
                                 RenderHardware::CommandList&                                        commands,
                                 const RenderHardware::Handle<RenderHardware::Texture>&              source,
                                 const std::vector<RenderHardware::Handle<RenderHardware::Texture>>& targets,
                                 float                                                               exposure,
                                 bool                                                                inverse,
                                 ToneMappingMode                                                     mode,
                                 const ColorGradingSettings&                                         grading,
                                 const RenderHardware::Handle<RenderHardware::Texture>&              userLut,
                                 const RenderHardware::Handle<RenderHardware::Texture>&              autoExposure,
                                 const LensSettings&                                                 lens,
                                 uint32_t                                                            frameIndex)
    {
        RecordExtent(device,
                     commands,
                     source,
                     targets,
                     exposure,
                     inverse,
                     mode,
                     grading,
                     userLut,
                     autoExposure,
                     source->GetDesc().Width,
                     source->GetDesc().Height,
                     targets.at(0),
                     lens,
                     frameIndex);
    }

    void ToneMappingPass::RecordUniformInverse(RenderHardware::Device&                                device,
                                               RenderHardware::CommandList&                           commands,
                                               const RenderHardware::Handle<RenderHardware::Texture>& source,
                                               const RenderHardware::Handle<RenderHardware::Texture>& target,
                                               float                                                  exposure,
                                               ToneMappingMode                                        mode,
                                               const ColorGradingSettings&                            grading,
                                               const RenderHardware::Handle<RenderHardware::Texture>& userLut,
                                               const RenderHardware::Handle<RenderHardware::Texture>& autoExposure)
    {
        using namespace RenderHardware;
        const auto& desc = target->GetDesc();
        const auto& input = source->GetDesc();
        // The copy is exact only for float targets covering the same pixels as the source
        // (a per-sample MSAA read, a different extent or a UNORM/sRGB re-encode are not).
        const bool floatTarget = desc.PixelFormat == Format::RGBA16Float || desc.PixelFormat == Format::RGBA32Float;
        if (input.Samples > 1 || desc.Samples > 1 || !floatTarget || input.Width != desc.Width ||
            input.Height != desc.Height)
        {
            Record(device, commands, source, {target}, exposure, true, mode, grading, userLut, autoExposure);
            return;
        }
        if (!m_Texel || m_Texel->GetDesc().PixelFormat != desc.PixelFormat)
        {
            TextureDesc texel;
            texel.PixelFormat = desc.PixelFormat;
            texel.Usage       = TextureUsage::RenderTarget | TextureUsage::Sampled;
            texel.DebugName   = "Uniform inverse tone mapping texel";
            m_Texel           = device.CreateTexture(texel);
        }
        // Create everything that can fail before recording, so a failed setup leaves no
        // recorded grading LUT bake behind in the cache.
        if (!m_FillProgram)
        {
            auto built = Shaders::Fill().Create(device);
            if (auto* error = std::get_if<AssetError>(&built))
                throw std::runtime_error(error->Message);
            m_FillProgram = std::get<Handle<RenderHardware::Shader>>(std::move(built));
            m_FillLayout  = device.CreateBindGroupLayout({0, {{0, BindingType::CombinedTextureSampler}}});
            m_FillSampler = device.CreateSampler({});
        }
        auto& pipeline = m_FillPipelines[{desc.PixelFormat, desc.Samples}];
        if (!pipeline)
        {
            PipelineDesc fill;
            fill.Program         = m_FillProgram;
            fill.Samples         = desc.Samples;
            fill.GroupLayouts    = {m_FillLayout};
            fill.ColorFormats    = {desc.PixelFormat};
            fill.Rasterizer.Cull = CullMode::None;
            fill.Blends.resize(1);
            pipeline = device.CreatePipeline(fill);
        }
        // The fragment at (0.5, 0.5) reads source texel (0, 0) and runs the same inverse program,
        // so the texel holds exactly the value every pixel of the full-size pass would write.
        RecordExtent(
            device, commands, source, {m_Texel}, exposure, true, mode, grading, userLut, autoExposure, 1, 1, target);
        RenderingDesc render;
        render.Colors.push_back({target, {}, LoadOp::Load});
        BindGroupDesc group;
        group.Layout  = m_FillLayout;
        group.Entries = {{0, {}, 0, 0, m_Texel, m_FillSampler}};
        commands.BeginRendering(render);
        commands.SetViewport({0, 0, float(desc.Width), float(desc.Height)});
        commands.SetScissor({0, 0, desc.Width, desc.Height});
        commands.BindPipeline(pipeline);
        commands.BindGroup(device.CreateBindGroup(group));
        commands.Draw(3);
        commands.EndRendering();
    }

    void ToneMappingPass::PreparePreviewShader() { Shaders::Tone(0).Product(); }

    bool ToneMappingPass::PreparePreview(RenderHardware::Device& device)
    {
        using RenderHardware::Format;
        const auto toHDR     = PipelineFor(device, {Format::RGBA16Float}, 1, false, false, true);
        const auto toDisplay = PipelineFor(device, {Format::RGBA8Unorm}, 1, false, false, true);
        return toHDR && toDisplay;
    }

    RenderHardware::Handle<RenderHardware::Pipeline>
    ToneMappingPass::PipelineFor(RenderHardware::Device&                    device,
                                 const std::vector<RenderHardware::Format>& formats,
                                 uint32_t                                   samples,
                                 bool                                       graded,
                                 bool                                       autoExposure,
                                 bool                                       asynchronous)
    {
        using namespace RenderHardware;
        auto& layout  = m_Layouts[graded][bool(autoExposure)];
        auto& program = m_Programs[samples > 1][graded][bool(autoExposure)];
        if (!program)
        {
            const auto& built = Shaders::Tone(4 * (samples > 1) + 2 * graded + autoExposure).Product();
            if (auto* error = std::get_if<AssetError>(&built))
                throw std::runtime_error(error->Message);
            program = device.CreateShader(std::get<ShaderData>(built));
            BindGroupLayoutDesc bindings {0,
                                          {{0, BindingType::UniformBuffer}, {1, BindingType::CombinedTextureSampler}}};
            if (graded)
                bindings.Entries.push_back({2, BindingType::CombinedTextureSampler});
            if (autoExposure)
                bindings.Entries.push_back({3, BindingType::CombinedTextureSampler});
            layout    = device.CreateBindGroupLayout(bindings);
            m_Sampler = device.CreateSampler({});
        }
        auto& state = m_Pipelines[{formats, samples | (graded ? 0x80000000u : 0u) | (autoExposure ? 0x40000000u : 0u)}];
        auto& pipeline = state.Ready;
        if (state.Pending.valid())
        {
            if (asynchronous && state.Pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return {};
            auto ready = std::move(state.Pending);
            pipeline   = ready.get();
        }
        if (!pipeline)
        {
            PipelineDesc desc;
            desc.Program         = program;
            desc.Samples         = samples;
            desc.GroupLayouts    = {layout};
            desc.ColorFormats    = formats;
            desc.Rasterizer.Cull = CullMode::None;
            desc.Blends.resize(formats.size());
            // Secondary compatibility target is preserved, as with all material draws.
            for (size_t i = 1; i < formats.size(); ++i)
                desc.Blends[i].WriteMask = 0;
            if (asynchronous)
            {
                state.Pending = device.CompilePipeline(desc);
                return {};
            }
            pipeline = device.CreatePipeline(desc);
        }
        return pipeline;
    }

    void ToneMappingPass::RecordExtent(RenderHardware::Device&                                             device,
                                       RenderHardware::CommandList&                                        commands,
                                       const RenderHardware::Handle<RenderHardware::Texture>&              source,
                                       const std::vector<RenderHardware::Handle<RenderHardware::Texture>>& targets,
                                       float                                                               exposure,
                                       bool                                                                inverse,
                                       ToneMappingMode                                                     mode,
                                       const ColorGradingSettings&                                         grading,
                                       const RenderHardware::Handle<RenderHardware::Texture>&              userLut,
                                       const RenderHardware::Handle<RenderHardware::Texture>&              autoExposure,
                                       uint32_t                                                            width,
                                       uint32_t                                                            height,
                                       const RenderHardware::Handle<RenderHardware::Texture>&              gradingKey,
                                       const LensSettings&                                                 lens,
                                       uint32_t                                                            frameIndex)
    {
        using namespace RenderHardware;
        const auto          samples = source->GetDesc().Samples;
        const auto          lut     = m_Grading.Record(device, commands, gradingKey, grading, userLut);
        const bool          graded  = bool(lut);
        std::vector<Format> formats;
        RenderingDesc       render;
        for (const auto& target : targets)
        {
            formats.push_back(target->GetDesc().PixelFormat);
            render.Colors.push_back({target, {}, LoadOp::Load});
        }
        auto        pipeline = PipelineFor(device, formats, samples, graded, bool(autoExposure), false);
        const auto& layout   = pipeline->GetDesc().GroupLayouts.front();

        const auto                     l = lens.Validated();
        const auto&                    v = l.Vignette;
        const auto&                    g = l.FilmGrain;
        const std::array<glm::vec4, 5> settings {
            {{EffectiveExposure(exposure),
              inverse ? 1.f : 0.f,
              float(mode),
              g.Intensity > 0 ? float(frameIndex >> 24) : 0.f},
             {float(width), float(height), v.Center},
             {v.Intensity, std::max(v.Smoothness, .0001f), v.Roundness, l.ChromaticAberration.Intensity},
             {v.Color, float(l.ChromaticAberration.Samples)},
             {g.Intensity, g.Response, g.Size, g.Intensity > 0 ? float(frameIndex & 0xffffffu) : 0.f}}};
        Handle<Buffer> buffer;
        for (const auto& entry : m_Uniforms)
            if (entry.first == settings)
            {
                buffer = entry.second;
                break;
            }
        if (!buffer)
        {
            // Recycle only a snapshot no command list can still reference. This also
            // avoids unbounded caching while an exposure slider changes every frame.
            auto reusable = std::find_if(
                m_Uniforms.begin(), m_Uniforms.end(), [](const auto& entry) { return entry.second.use_count() == 1; });
            if (reusable == m_Uniforms.end())
            {
                m_Uniforms.emplace_back(
                    settings, device.CreateBuffer({sizeof(settings), BufferUsage::Uniform, MemoryUsage::Upload}));
                reusable = std::prev(m_Uniforms.end());
            }
            reusable->first = settings;
            buffer          = reusable->second;
            buffer->Write(0, &settings, sizeof(settings));
        }
        BindGroupDesc group;
        group.Layout  = layout;
        group.Entries = {{0, buffer}, {1, {}, 0, 0, source, m_Sampler}};
        if (graded)
            group.Entries.push_back({2, {}, 0, 0, lut, m_Sampler});
        if (autoExposure)
            group.Entries.push_back({3, {}, 0, 0, autoExposure, m_Sampler});
        commands.BeginRendering(render);
        commands.SetViewport({0, 0, float(width), float(height)});
        commands.SetScissor({0, 0, width, height});
        commands.BindPipeline(pipeline);
        commands.BindGroup(device.CreateBindGroup(group));
        commands.Draw(3);
        commands.EndRendering();
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Tone {
        8,
        [](unsigned i) -> Shaders::Source {
            const bool graded = i & 2, autoExposure = i & 1, multisampled = i & 4;
            return {
                "ACES fitted + sRGB",
                R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2 - 1, 0, 1);
})",
                [&] {
                    std::string fragment = R"(#version 450
layout(set=0,binding=0,std140) uniform Parameters { vec4 Settings, Geometry, Vignette, FilterColor, Grain; } p;
layout(set=0,binding=1) uniform sampler2D InputColor;
layout(location=0) out vec4 Color;

float noise(uvec2 pixel,uint frame) {
    uint h=pixel.x*0x9e3779b9u ^ pixel.y*0x85ebca6bu ^ frame*0xc2b2ae35u;
    h=(h^(h>>16))*0x7feb352du;
    h=(h^(h>>15))*0x846ca68bu;
    return float((h^(h>>16))>>8)/16777215.-.5;
}
vec3 spectral(vec2 uv,vec2 delta) {
    vec3 sum=vec3(0), weights=vec3(0);
    for(int i=0;i<int(p.FilterColor.a);++i) {
        float t=2.*float(i)/(p.FilterColor.a-1.)-1.;
        vec3 w=max(1.-abs(vec3(t+1.,t,t-1.)),0.);
        vec2 pos=uv+delta*t*.04*p.Vignette.w;
#ifdef MULTISAMPLE
        vec3 rgb=texelFetch(InputColor,ivec2(clamp(pos*p.Geometry.xy,vec2(0),p.Geometry.xy-1.)),gl_SampleID).rgb;
#else
        vec3 rgb=textureLod(InputColor,clamp(pos,.5/p.Geometry.xy,1.-.5/p.Geometry.xy),0.).rgb;
#endif
        sum+=rgb*w;
        weights+=w;
    }
    return sum/weights;
}
vec3 encodeSRGB(vec3 c) {
    return mix(12.92*c, 1.055*pow(c, vec3(1.0/2.4))-0.055, greaterThan(c,vec3(0.0031308)));
}
vec3 decodeSRGB(vec3 c) {
    return mix(c/12.92, pow((c+0.055)/1.055,vec3(2.4)), greaterThan(c,vec3(0.04045)));
}
// KhronosGroup/ToneMapping, PBR_Neutral/pbrNeutral.glsl (linear Rec.709).
vec3 neutral(vec3 v) {
    float m = min(v.r,min(v.g,v.b));
    v -= m < .08 ? m-6.25*m*m : .04;
    float peak = max(v.r,max(v.g,v.b));
    if (peak < .76) return v;
    float compressed = 1.-.0576/(peak-.52);
    return mix(v*(compressed/peak),vec3(compressed),1.-1./(1.+.15*(peak-compressed)));
}
// AgX base polynomial approximation: https://iolite-engine.com/blog_posts/minimal_agx_implementation
// Rec.709 inset/outset; log2 bounds -12.47393 to 4.026069; output is linearized before sRGB.
vec3 agx(vec3 v) {
    const mat3 inset = mat3(.842479062253094,.0423282422610123,.0423756549057051,
                            .0784335999999992,.878468636469772,.0784336,
                            .0792237451477643,.0791661274605434,.879142973793104);
    v = clamp((log2(max(inset*v,vec3(1e-10)))+12.47393)/16.5,0,1);
    vec3 v2=v*v, v4=v2*v2;
    v = 15.5*v4*v2-40.14*v4*v+31.96*v4-6.868*v2*v+.4298*v2+.1191*v-.00232;
    // ASC CDL looks used by Minimal AgX and Filament's AgxToneMapper.
    if (p.Settings.z >= 4.) {
        float luma=dot(v,vec3(.2126,.7152,.0722));
        vec3 slope=p.Settings.z==5. ? vec3(1.,.9,.5) : vec3(1.);
        float power=p.Settings.z==5. ? .8 : 1.35;
        float saturation=p.Settings.z==5. ? 1.3 : 1.4;
        v=luma+saturation*(pow(max(v*slope,vec3(0)),vec3(power))-luma);
    }
    v = inverse(inset)*v;
    return clamp(pow(max(v,vec3(0)),vec3(2.2)),0,1);
}
vec3 tonemap(vec3 x) {
    if (p.Settings.z == 1.) return clamp(x,0,1);
    if (p.Settings.z == 2. || p.Settings.z >= 4.) return agx(x);
    if (p.Settings.z == 3.) return neutral(x);
    // Narkowicz ACES fitted curve: https://knarkowicz.wordpress.com/2016/01/06/aces-filmic-tone-mapping-curve/
    return clamp((x*(2.51*x+0.03))/(x*(2.43*x+0.59)+0.14),0,1);
}
// New view transforms are coupled RGB functions. Solve their inverse at display/HDR
// compatibility boundaries; clamped highlights have no unique inverse.
vec3 inverseView(vec3 y) {
    vec3 x=max(y,vec3(1e-5));
    for(int i=0;i<24;++i) {
        vec3 f=tonemap(x), h=max(x*.002,vec3(.0001));
        mat3 jac=mat3((tonemap(x+vec3(h.x,0,0))-f)/h.x,
                      (tonemap(x+vec3(0,h.y,0))-f)/h.y,
                      (tonemap(x+vec3(0,0,h.z))-f)/h.z);
        if(abs(determinant(jac))<1e-10) break;
        vec3 step=inverse(jac)*(f-y);
        x=max(x-clamp(step,-x*.5,x*.5),vec3(0));
    }
    return x;
}
void main() {
    vec4 sampleColor = texelFetch(InputColor, ivec2(gl_FragCoord.xy), 0);
    if (p.Settings.y != 0) {
        vec3 y = decodeSRGB(sampleColor.rgb);
        if (p.Settings.z == 1.0) { Color=vec4(y/p.Settings.x,sampleColor.a); return; }
        if (p.Settings.z >= 2.) { Color=vec4(inverseView(y)/p.Settings.x,sampleColor.a); return; }
        vec3 b = 0.59*y-0.03;
        vec3 a = 2.43*y-2.51;
        vec3 c = 0.14*y;
        vec3 x = 2*c / max(sqrt(b*b-4*a*c)-b, vec3(1e-8));
        Color = vec4(x/p.Settings.x, sampleColor.a);
    } else {
        vec2 uv=gl_FragCoord.xy/p.Geometry.xy, delta=uv-p.Geometry.zw;
        if(p.Vignette.w>0.) sampleColor.rgb=spectral(uv,delta);
        if(p.Vignette.x>0.) {
            vec2 scale=mix(vec2(1.),p.Geometry.xy/min(p.Geometry.x,p.Geometry.y),p.Vignette.z);
            float falloff=smoothstep(1.-p.Vignette.y,1.,2.*length(delta*scale));
            sampleColor.rgb*=mix(vec3(1),p.FilterColor.rgb,p.Vignette.x*falloff);
        }
        vec3 x = max(sampleColor.rgb,vec3(0))*p.Settings.x;
        // Divide first for large values: no half-float intermediate clamping.
        vec3 mapped = tonemap(x);
        Color = vec4(encodeSRGB(mapped),sampleColor.a);
        if(p.Grain.x>0.) {
            float response=1.-p.Grain.y*clamp(dot(Color.rgb,vec3(.2126,.7152,.0722)),0.,1.);
            Color.rgb+=.2*p.Grain.x*response*noise(uvec2(gl_FragCoord.xy/p.Grain.z),uint(p.Grain.w)+(uint(p.Settings.w)<<24));
        }
    }
})";
                    if (graded)
                    {
                        auto at = fragment.find("vec3 encodeSRGB");
                        fragment.insert(at, R"(layout(set=0,binding=2) uniform sampler3D GradingLut;
vec3 grade(vec3 c) {
    vec3 uv=clamp((log2(max(c,vec3(exp2(-12.))))+12.)/24.,0,1);
    return exp2(texture(GradingLut,uv*(31./32.)+.5/32.).rgb*24.-12.);
}
)");
                        at = fragment.find("vec3 tonemap(vec3 x) {");
                        fragment.insert(at + std::string("vec3 tonemap(vec3 x) {").size(), "x=grade(x);\n");
                        at = fragment.find("if (p.Settings.z == 1.0)");
                        fragment.replace(at, std::string("if (p.Settings.z == 1.0)").size(), "if (false)");
                        at = fragment.find("if (p.Settings.z >= 2.)");
                        fragment.replace(at, std::string("if (p.Settings.z >= 2.)").size(), "if (true)");
                    }
                    if (autoExposure)
                    {
                        auto at = fragment.find("vec3 encodeSRGB");
                        fragment.insert(at,
                                        "layout(set=0,binding=3) uniform sampler2D AutoExposure;\nfloat "
                                        "exposure(){return texelFetch(AutoExposure,ivec2(0),0).r;}\n");
                        for (size_t index = 0; (index = fragment.find("p.Settings.x", index)) != std::string::npos;
                             index += 10)
                            fragment.replace(index, 12, "exposure()");
                    }
                    if (multisampled)
                    {
                        fragment.insert(fragment.find('\n') + 1, "#define MULTISAMPLE\n");
                        auto at = fragment.find("uniform sampler2D InputColor;");
                        fragment.replace(
                            at, std::string("uniform sampler2D InputColor;").size(), "uniform sampler2DMS InputColor;");
                        at = fragment.find("ivec2(gl_FragCoord.xy), 0");
                        fragment.replace(
                            at, std::string("ivec2(gl_FragCoord.xy), 0").size(), "ivec2(gl_FragCoord.xy), gl_SampleID");
                    }
                    return fragment;
                }()};
        }};

    const Shaders::Family Shaders::Fill {1, [](unsigned) -> Shaders::Source {
                                             return {"Uniform inverse tone mapping fill",
                                                     R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2 - 1, 0, 1);
})",
                                                     R"(#version 450
layout(set=0,binding=0) uniform sampler2D Value;
layout(location=0) out vec4 Color;
void main() { Color = texelFetch(Value, ivec2(0), 0); })"};
                                         }};
#endif

} // namespace Kans
