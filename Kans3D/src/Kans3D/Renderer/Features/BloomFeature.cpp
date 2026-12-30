#include "kspch.h"
#include "BloomFeature.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Library/InternalShader.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
namespace Kans
{
    std::vector<glm::uvec2> BloomFeature::Levels(glm::uvec2 viewport, uint32_t mipLimit)
    {
        // Seven levels at 1080p; doubling height adds one. No width-dependent diffusion.
        const int count =
            std::clamp(int(std::floor(std::log2(std::max(1u, viewport.y) / 1080.0f * (540.0f / 8.0f)))) + 1, 1, 10);
        auto                    size = glm::max(viewport / 2u, glm::uvec2(1));
        std::vector<glm::uvec2> levels {size};
        for (int i = 1; i < count && uint32_t(i) < mipLimit; ++i)
        {
            auto next = glm::max(size / 2u, glm::uvec2(1));
            if (std::min(next.x, next.y) < 8)
                break;
            levels.push_back(next);
            size = next;
        }
        return levels;
    }
    void BloomFeature::Prepare(RenderView& view, RenderFrame& frame)
    {
        view.BloomMipCount     = 0;
        const auto post        = view.GetPostProcessSettings();
        frame.DeferToneMapping |= post.Bloom.Enabled && post.Bloom.Intensity > 0;
    }
    void BloomFeature::AddPasses(RenderExtensionPoint, const RenderFeatureContext& context)
    {
        auto*      frame = context.Frame;
        const auto post  = context.View.GetPostProcessSettings();
        const auto& b    = post.Bloom;
        const auto& lens = post.Lens;
        const bool bloomEnabled = b.Enabled && b.Intensity > 0;
        // A display-only submission still needs the final lens resolve.
        if (!frame || (!bloomEnabled && lens.Halation.Intensity == 0 &&
                       (frame->PostProcessHDR || !lens.Active())))
            return;
        auto&       graph    = context.Graph;
        const float exposure = post.Exposure;
        const auto  hdr      = graph.ImportTexture("SceneHDR", frame->Output.GetHDR());
        if (!frame->PostProcessHDR)
        {
            const auto display = graph.ImportTexture("BloomDisplayInput", frame->Output.GetColors()[0]);
            graph.AddPass("Bloom HDR prefill",
                          {{display, GraphAccess::SampledRead}, {hdr, GraphAccess::ColorWrite}},
                          [frame, exposure](auto& c) {
                              frame->Services.GetToneMapping().Record(
                                  c.Device,
                                  c.Commands,
                                  frame->Output.GetColors()[0],
                                  {frame->Output.GetHDR()},
                                  exposure,
                                  true,
                                  frame->View.GetPostProcessSettings().ToneMapping,
                                  frame->View.GetPostProcessSettings().ColorGrading,
                                  frame->View.Assets &&
                                          frame->View.GetPostProcessSettings().ColorGrading.LUT.IsValid() ?
                                      frame->View.Assets->GetTextureResource(
                                          frame->View.GetPostProcessSettings().ColorGrading.LUT) :
                                      RenderHardware::Handle<RenderHardware::Texture> {},
                                  frame->View.GPUExposure);
                          });
        }
        auto       dirt           = bloomEnabled && b.DirtTexture.IsValid() && b.DirtIntensity > 0 && frame->Assets() ?
                                        frame->Assets()->GetTextureResource(b.DirtTexture) :
                                        RenderHardware::Handle<RenderHardware::Texture> {};
        const auto mipLimit       = context.View.BloomMipLimit;
        if (bloomEnabled)
            frame->View.BloomMipCount = uint32_t(Levels(context.View.Viewport, mipLimit).size());
        AddBloomPasses(graph, hdr, context.View.Viewport, b, exposure, dirt, context.View.GPUExposure, mipLimit, lens);
        frame->PostProcessHDR = true;
    }
    GraphTexture BloomFeature::AddBloomPasses(RenderGraph&                                    graph,
                                              GraphTexture                                    hdr,
                                              glm::uvec2                                      viewport,
                                              const BloomSettings&                            settings,
                                              float                                           exposure,
                                              RenderHardware::Handle<RenderHardware::Texture> dirt,
                                              RenderHardware::Handle<RenderHardware::Texture> autoExposure,
                                              uint32_t                                        mipLimit,
                                              const LensSettings&                             lens)
    {
        using namespace RenderHardware;
        const auto b = settings.Validated();
        const bool enabled = b.Enabled && b.Intensity > 0;
        const auto h       = lens.Validated().Halation;
        if (!enabled && h.Intensity == 0)
            return hdr;
        const auto levels = Levels(viewport, mipLimit);
        Parameters parameters;
        parameters.Lens    = {b.AnamorphicRatio, h.Intensity, h.Threshold, h.Radius};
        parameters.Curve   = {b.Threshold, b.Threshold * b.Knee, b.Clamp, ToneMappingPass::EffectiveExposure(exposure)};
        parameters.Options = {0, b.Scatter, b.HighQualityFiltering ? 1 : 0, b.Intensity};
        parameters.Tint    = glm::vec4(b.Tint, dirt ? b.DirtIntensity : 0);
        auto create        = [&](std::string name, glm::uvec2 size) {
            TextureDesc desc;
            desc.Width       = size.x;
            desc.Height      = size.y;
            desc.PixelFormat = Format::RGBA16Float;
            desc.Usage       = RenderHardware::TextureUsage::RenderTarget | RenderHardware::TextureUsage::Sampled |
                               RenderHardware::TextureUsage::CopySource;
            return graph.CreateTexture(std::move(name), desc);
        };
        auto add = [&](std::string  name,
                       unsigned     stage,
                       GraphTexture source,
                       GraphTexture fine,
                       GraphTexture target,
                       glm::uvec2   size,
                       GraphTexture dirtID) {
            auto p       = parameters;
            p.OutputSize = {float(size.x), float(size.y), 0, 0};
            p.Options.x  = float(stage);
            if (autoExposure)
                p.Curve.w = -1;
            std::vector<GraphUse> uses {{source, GraphAccess::SampledRead}};
            if (fine != source)
                uses.push_back({fine, GraphAccess::SampledRead});
            if (dirtID != source && dirtID != fine)
                uses.push_back({dirtID, GraphAccess::SampledRead});
            uses.push_back(
                {target, (stage == 4 || stage == 5) ? GraphAccess::ColorReadWrite : GraphAccess::ColorWrite});
            auto           prepared = std::make_shared<Prepared>();
            const unsigned kind     = stage == 4 ? 1 : stage == 5 ? 2 : 0;
            const auto     pass     = graph.AddPass(
                std::move(name),
                std::move(uses),
                [prepared, kind, source, fine, target, dirtID, size, autoExposure](auto& c) {
                    BindGroupDesc group;
                    group.Layout  = prepared->Layout;
                    group.Entries = {{0, prepared->Uniforms},
                                     {1, {}, 0, 0, c.Texture(source), prepared->Sampler},
                                     {2, {}, 0, 0, c.Texture(fine), prepared->Sampler},
                                     {3, {}, 0, 0, c.Texture(dirtID), prepared->Sampler},
                                     {4, {}, 0, 0, autoExposure ? autoExposure : c.Texture(source), prepared->Sampler}};
                    RenderingDesc render;
                    render.Colors.push_back({c.Texture(target), {}, kind ? LoadOp::Load : LoadOp::Discard});
                    c.Commands.BeginRendering(render);
                    c.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
                    c.Commands.SetScissor({0, 0, size.x, size.y});
                    c.Commands.BindPipeline(prepared->Pipeline);
                    c.Commands.BindGroup(c.Device.CreateBindGroup(group));
                    c.Commands.Draw(3);
                    c.Commands.EndRendering();
                },
                false,
                GraphPassKind::Graphics,
                RenderGraph::Recording::Parallel);
            graph.SetPassPreparation(
                pass, [this, prepared, kind, p](Device& device) { *prepared = PreparePass(device, kind, p); });
        };
        std::vector<GraphTexture> down;
        for (size_t i = 0; i < (enabled ? levels.size() : 1u); ++i)
        {
            const auto image  = create(enabled ? "BloomDown" + std::to_string(i) : "HalationDown", levels[i]);
            const auto source = i ? down.back() : hdr;
            add(i ? (i == 1 ? "Bloom Downsample Karis 1" : "Bloom Downsample 13-tap " + std::to_string(i)) :
                    (enabled ? "Bloom Prefilter" : "Halation Prefilter"),
                i ? (i == 1 ? 1 : 2) : (enabled ? 0 : 8),
                source,
                source,
                image,
                levels[i],
                source);
            down.push_back(image);
        }
        auto bloom = down.back();
        for (int i = int(down.size()) - 2; i >= 0; --i)
        {
            auto up = create("BloomUp" + std::to_string(i), levels[i]);
            // Keep the distribution over screen-space scales anchored at 1080p. Missing
            // subpixel fine levels fold their convex weights into level zero; extra fine
            // levels at higher resolutions pass through until the reference scale. Each
            // reconstruction remains lerp(fine, tent(coarse), scatter), with no energy gain.
            const float offset   = std::log2(std::max(1u, viewport.y) / 1080.0f);
            const float previous = i ? std::max(0.0f, float(i) - offset) : 0.0f;
            const float exponent = std::max(0.0f, float(i + 1) - offset) - previous;
            parameters.Options.y = exponent == 0 ? 1.0f : std::pow(b.Scatter, exponent);
            add("Bloom Upsample tent " + std::to_string(i), 3, bloom, down[i], up, levels[i], bloom);
            bloom = up;
        }
        if (enabled)
        {
            const auto dirtID = dirt ? graph.ImportTexture("BloomDirt", std::move(dirt)) : bloom;
            add("Bloom Composite", b.Mode == BloomSettings::Additive ? 4 : 5, bloom, bloom, hdr, viewport, dirtID);
        }
        if (h.Intensity > 0)
        {
            // Level zero carries the independent, linear highlight mask in alpha.
            auto blur = create("HalationBlur", levels.front());
            add("Halation horizontal", 6, down.front(), down.front(), blur, levels.front(), down.front());
            auto glow = create("HalationGlow", levels.front());
            add("Halation vertical", 7, blur, blur, glow, levels.front(), blur);
            parameters.Tint      = glm::vec4(h.Tint, 0);
            parameters.Options.z = -1;
            add("Halation composite", 4, glow, glow, hdr, viewport, glow);
        }
        return bloom;
    }
    BloomFeature::Prepared
    BloomFeature::PreparePass(RenderHardware::Device& device, unsigned kind, const Parameters& parameters)
    {
        using namespace RenderHardware;
        if (!m_Shader)
        {
            auto built = Shaders::Bloom().Create(device);
            if (auto* error = std::get_if<AssetError>(&built))
                throw std::runtime_error(error->Message);
            m_Shader = std::get<Handle<RenderHardware::Shader>>(std::move(built));
            m_Layout = device.CreateBindGroupLayout({0,
                                                     {{0, BindingType::UniformBuffer},
                                                      {1, BindingType::CombinedTextureSampler},
                                                      {2, BindingType::CombinedTextureSampler},
                                                      {3, BindingType::CombinedTextureSampler},
                                                      {4, BindingType::CombinedTextureSampler}}});
            SamplerDesc sampler;
            sampler.U = sampler.V = sampler.W = AddressMode::ClampToEdge;
            m_Sampler                         = device.CreateSampler(sampler);
        }
        auto& pipeline = m_Pipelines[kind];
        if (!pipeline)
        {
            PipelineDesc desc;
            desc.Program         = m_Shader;
            desc.DebugName       = kind == 0 ? "Bloom/Filter" : kind == 1 ? "Bloom/Add" : "Bloom/Dirt";
            desc.GroupLayouts    = {m_Layout};
            desc.ColorFormats    = {Format::RGBA16Float};
            desc.Rasterizer.Cull = CullMode::None;
            desc.Blends.resize(1);
            if (kind)
            {
                auto& blend            = desc.Blends[0];
                blend.Enabled          = true;
                blend.WriteMask        = 7;
                blend.DestinationColor = kind == 1 ? BlendFactor::One : BlendFactor::OneMinusSourceAlpha;
            }
            pipeline = device.CreatePipeline(desc);
        }
        auto buffer = device.CreateBuffer({sizeof(parameters), BufferUsage::Uniform, MemoryUsage::Upload});
        buffer->Write(0, &parameters, sizeof(parameters));
        return {pipeline, m_Layout, m_Sampler, std::move(buffer)};
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::Bloom {1, [](unsigned) -> Shaders::Source {
                                              return {"Jimenez bloom",
                                                      R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p*2-1,0,1);
})",
                                                      R"(#version 450
layout(set=0,binding=0,std140) uniform Parameters { vec4 OutputSize; vec4 Curve; vec4 Options; vec4 Tint; vec4 Lens; } p;
layout(set=0,binding=1) uniform sampler2D InputColor;
layout(set=0,binding=2) uniform sampler2D FineColor;
layout(set=0,binding=3) uniform sampler2D Dirt;
layout(set=0,binding=4) uniform sampler2D AutomaticExposure;
layout(location=0) out vec4 Color;
float exposure() { return p.Curve.w>=0. ? p.Curve.w : texelFetch(AutomaticExposure,ivec2(0),0).r; }
float luma(vec3 c) { return dot(c,vec3(0.2126,0.7152,0.0722)); }
vec3 sampleAt(vec2 uv, vec2 offset) { return texture(InputColor,uv+offset/vec2(textureSize(InputColor,0))).rgb; }
vec3 prefilter(vec3 c) {
    c = max(c,vec3(0))*exposure();
    float brightness = max(c.r,max(c.g,c.b));
    float soft = clamp(brightness-p.Curve.x+p.Curve.y,0,2*p.Curve.y);
    soft = soft*soft/max(4*p.Curve.y,1e-8);
    c *= max(soft,brightness-p.Curve.x)/max(brightness,1e-8);
    // Clamp in exposed luminance units, then return to the scene's radiance units.
    c *= min(1,p.Curve.z/max(luma(c),1e-8));
    return min(c/exposure(),vec3(65472));
}
vec3 group4(vec3 a, vec3 b, vec3 c, vec3 d, bool karis) {
    if (!karis) return (a+b+c+d)*0.25;
    vec4 w = 1/(1+vec4(luma(a),luma(b),luma(c),luma(d))*exposure());
    return (a*w.x+b*w.y+c*w.z+d*w.w)/dot(w,vec4(1));
}
vec3 down13(vec2 uv, bool karis) {
    vec3 a=sampleAt(uv,vec2(-2,-2)), b=sampleAt(uv,vec2(0,-2)), c=sampleAt(uv,vec2(2,-2));
    vec3 d=sampleAt(uv,vec2(-2,0)), e=sampleAt(uv,vec2(0,0)), f=sampleAt(uv,vec2(2,0));
    vec3 g=sampleAt(uv,vec2(-2,2)), h=sampleAt(uv,vec2(0,2)), i=sampleAt(uv,vec2(2,2));
    vec3 j=sampleAt(uv,vec2(-1,-1)), k=sampleAt(uv,vec2(1,-1));
    vec3 l=sampleAt(uv,vec2(-1,1)), m=sampleAt(uv,vec2(1,1));
    return 0.125*(group4(a,b,d,e,karis)+group4(b,c,e,f,karis)+group4(d,e,g,h,karis)+group4(e,f,h,i,karis))
          +0.5*group4(j,k,l,m,karis);
}
vec3 tent(vec2 uv) {
    if(p.Lens.x!=0.) {
        vec2 extent=1.+3.*max(vec2(p.Lens.x,-p.Lens.x),vec2(0));
        vec3 result=vec3(0);
        for(int y=-1;y<=1;++y) for(int x=-1;x<=1;++x)
            result+=sampleAt(uv,vec2(x,y)*extent)*float((2-abs(x))*(2-abs(y)));
        return result/16.;
    }
    vec3 c=sampleAt(uv,vec2(0))*4;
    c+=2*(sampleAt(uv,vec2(-1,0))+sampleAt(uv,vec2(1,0))+sampleAt(uv,vec2(0,-1))+sampleAt(uv,vec2(0,1)));
    c+=sampleAt(uv,vec2(-1,-1))+sampleAt(uv,vec2(1,-1))+sampleAt(uv,vec2(-1,1))+sampleAt(uv,vec2(1,1));
    return c/16;
}
vec3 bicubic(vec2 uv) {
    vec2 size=vec2(textureSize(InputColor,0)), xy=uv*size-0.5, f=fract(xy), base=floor(xy);
    vec2 w0=(1-f)*(1-f)*(1-f)/6;
    vec2 w1=(3*f*f*f-6*f*f+4)/6;
    vec2 w2=(-3*f*f*f+3*f*f+3*f+1)/6;
    vec2 w3=f*f*f/6;
    vec2 g0=w0+w1, g1=w2+w3;
    vec2 h0=(base-1+w1/g0+0.5)/size, h1=(base+1+w3/g1+0.5)/size;
    return texture(InputColor,h0).rgb*g0.x*g0.y + texture(InputColor,vec2(h1.x,h0.y)).rgb*g1.x*g0.y
         + texture(InputColor,vec2(h0.x,h1.y)).rgb*g0.x*g1.y + texture(InputColor,h1).rgb*g1.x*g1.y;
}
// The final upsample integrates a wider tent along the selected axis.
vec3 bicubic(vec2 uv);
vec3 stretched(vec2 uv) {
    float radius=1.+12.*abs(p.Lens.x);
    vec2 stepUV=(p.Lens.x>0.?vec2(1,0):vec2(0,1))/vec2(textureSize(InputColor,0));
    vec3 sum=vec3(0);
    float total=0.;
    for(int i=-int(radius);i<=int(radius);++i) {
        float w=radius-abs(float(i));
        vec2 tap=uv+stepUV*i;
        sum+=(p.Options.z!=0.?bicubic(tap):textureLod(InputColor,tap,0.).rgb)*w;
        total+=w;
    }
    return sum/total;
}
float highlights() {
    ivec2 start=2*ivec2(gl_FragCoord.xy), size=textureSize(InputColor,0);
    ivec2 end=min(start+2,size);
    // Fold the odd last row/column into the final block.
    if(end.x==size.x-1) end.x++;
    if(end.y==size.y-1) end.y++;
    float sum=0.;
    for(int y=start.y;y<end.y;++y)
        for(int x=start.x;x<end.x;++x){
            vec3 c=texelFetch(InputColor,ivec2(x,y),0).rgb;
            sum+=max(luma(c)-p.Lens.z,0.);
        }
    return min(65472.,sum*.25);
}
// Zero extension and a unit-sum tent can only lose energy at the edges.
float halo(ivec2 at,ivec2 axis) {
    float support=1.+p.Lens.w*.5;
    float sum=0.,total=0.;
    ivec2 size=textureSize(InputColor,0);
    for(int i=-int(support);i<=int(support);++i){
        float weight=support-abs(float(i));
        ivec2 q=at+i*axis;
        if(all(greaterThanEqual(q,ivec2(0))) && all(lessThan(q,size)))
            sum+=weight*texelFetch(InputColor,q,0).a;
        total+=weight;
    }
    return sum/total;
}
void main() {
    vec2 uv=gl_FragCoord.xy/p.OutputSize.xy;
    int stage=int(p.Options.x);
    vec3 c;
    if(stage==8){Color=vec4(0,0,0,highlights());return;}
    if(stage==6 || stage==7){Color=vec4(0,0,0,halo(ivec2(gl_FragCoord.xy),stage==6?ivec2(1,0):ivec2(0,1)));return;}
    if(stage==4 && p.Options.z<0.) {
        vec2 pixel=gl_FragCoord.xy*.5-.5;
        ivec2 base=ivec2(floor(pixel));
        float glow=0.;
        for(int y=0;y<2;++y) for(int x=0;x<2;++x){
            ivec2 q=base+ivec2(x,y);
            vec2 weight=1.-abs(pixel-vec2(q));
            if(all(greaterThanEqual(q,ivec2(0))) && all(lessThan(q,textureSize(InputColor,0))))
                glow+=texelFetch(InputColor,q,0).a*weight.x*weight.y;
        }
        Color=vec4(clamp(glow*p.Lens.y*p.Tint.rgb,0.,16368.),1);
        return;
    }
    if (stage==0) {
        c=0.25*(prefilter(sampleAt(uv,vec2(-0.5,-0.5)))+prefilter(sampleAt(uv,vec2(0.5,-0.5)))
               +prefilter(sampleAt(uv,vec2(-0.5,0.5)))+prefilter(sampleAt(uv,vec2(0.5,0.5))));
    } else if (stage<=2) c=down13(uv,stage==1);
    else if (stage==3) c=mix(texture(FineColor,uv).rgb,tent(uv),p.Options.y);
    else {
        c=p.Lens.x!=0.?stretched(uv):p.Options.z!=0 ? bicubic(uv) : texture(InputColor,uv).rgb;
        c*=p.Tint.rgb*p.Options.w;
        if (p.Tint.w>0) c*=1+p.Tint.w*texture(Dirt,uv).rgb;
        c=min(c,vec3(65472));
    }
    // Each additive pass can consume one quarter of the binary16 range.
    Color=vec4(clamp(c,-65504.,stage==4 ? 16368. : 65504.),stage==5 ? p.Options.w : 1);
    if(stage==0 && p.Lens.y>0.) Color.a=highlights();
})"};
                                          }};
#endif

} // namespace Kans
