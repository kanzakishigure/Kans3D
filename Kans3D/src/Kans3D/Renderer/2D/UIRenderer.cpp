#include "kspch.h"
#include "Kans3D/Renderer/2D/UIRenderer.h"
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/UI/UICaret.h"
namespace Kans
{
    namespace RH = RenderHardware;
    namespace
    {
        const char* VertexSource   = R"(#version 450
layout(location=0) in vec2 position;
layout(location=1) in vec2 inUV;
layout(location=2) in vec4 inColor;
layout(location=3) in vec4 inRect;
layout(location=4) in vec4 inMetrics;
layout(location=5) in vec4 inOutline;
layout(location=6) in vec4 inShadow;
layout(location=7) in vec4 inEffects;
layout(set=0,binding=0,std140) uniform Draw { mat4 MVP; vec4 Clip; vec4 Flags; } d;
layout(location=0) out vec2 uv;
layout(location=1) out vec4 color;
layout(location=2) flat out vec4 rect;
layout(location=3) flat out vec4 metrics;
layout(location=4) flat out vec4 outline;
layout(location=5) flat out vec4 shadow;
layout(location=6) flat out vec4 effects;
layout(location=9) out vec2 localPosition;
layout(location=7) out vec2 canvasPosition;
layout(location=8) out vec2 borderUV;
void main() {
    localPosition=inEffects.xy;
    borderUV=inRect.xy;
    uv=inUV; color=inColor; rect=inRect; metrics=inMetrics;
    outline=inOutline; shadow=inShadow; effects=inEffects; canvasPosition=position;
    gl_Position=d.MVP*vec4(position,0,1);
})";
        const char* FragmentSource = R"(#version 450
#include <Kans3D/MSDF.glsl>
layout(set=0,binding=0,std140) uniform Draw { mat4 MVP; vec4 Clip; vec4 Flags; } d;
layout(set=0,binding=1) uniform sampler2D image;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 color;
layout(location=2) flat in vec4 rect;
layout(location=3) flat in vec4 metrics;
layout(location=4) flat in vec4 outline;
layout(location=5) flat in vec4 shadow;
layout(location=6) flat in vec4 effects;
layout(location=9) in vec2 localPosition;
layout(location=7) in vec2 canvasPosition;
layout(location=8) in vec2 borderUV;
layout(location=0) out vec4 outputColor;
vec3 linearColor(vec3 c) { return mix(c/12.92,pow((max(c,vec3(0))+.055)/1.055,vec3(2.4)),greaterThan(c,vec3(.04045))); }
vec4 tint(vec4 c) { return vec4(d.Flags.x>0 ? linearColor(c.rgb) : c.rgb,c.a); }
// Stay half a texel inside the glyph so bilinear taps never mix in a neighbouring glyph's channels.
vec4 inner() { vec2 h=.5/vec2(textureSize(image,0)); return vec4(rect.xy+h,rect.zw-h); }
float sdf(vec2 p) { vec4 r=inner(); vec2 q=clamp(p,r.xy,r.zw); return textureLod(image,q,0).a-length((p-q)*vec2(textureSize(image,0)))/metrics.x; }
// The shadow at a point of the picture; the softness is in em.
float shadowAt(vec2 p, float range, float softness)
{
    float disc=msdfShadowDisc(metrics.x,softness*metrics.y);
    float edge=min(softness*metrics.y/metrics.x,.5)*range;
    if(disc<=0) return msdfSoftShadow(sdf(p),range,0,edge);
    float sum=0;
    for(int i=0;i<MSDF_SHADOW_TAPS;++i)
        sum+=msdfSoftShadow(sdf(p+msdfShadowTap(i,disc)/vec2(textureSize(image,0))),range,0,edge);
    return sum/float(MSDF_SHADOW_TAPS);
}
// Test each arc independently. An asymmetric radius can extend past either centre line.
float corner(vec2 p, float radius)
{
    vec2 q = vec2(radius) - p;
    return length(max(q, vec2(0))) + min(max(q.x,q.y),0.0) - radius;
}
float boxDistance(vec2 p, vec2 size, vec4 radii)
{
    vec2 opposite = size - p;
    return max(max(corner(p, radii.x), corner(vec2(opposite.x,p.y), radii.y)),
               max(corner(opposite, radii.z), corner(vec2(p.x,opposite.y), radii.w)));
}
vec4 shaped(vec4 fill)
{
    float dist = boxDistance(localPosition, effects.zw, outline);
    float pixel = max(length(vec2(dFdx(dist), dFdy(dist))), .00001);
    float outer = clamp(.5 - dist/pixel, 0., 1.);
    float inside = clamp(.5 - (dist+metrics.x)/pixel, 0., outer);
    vec4 stroke = tint(shadow);
    // Composite the stroke over the picture before applying inherited opacity.
    float b = (outer-inside)*stroke.a;
    float f = (outer-b)*fill.a;
    float a = b+f;
    return vec4((stroke.rgb*b + fill.rgb*f)/max(a,.000001), a*metrics.y);
}
void main() {
    if (any(lessThan(canvasPosition,d.Clip.xy)) || any(greaterThanEqual(canvasPosition,d.Clip.zw))) discard;
    vec4 c=tint(color);
    if(metrics.z<.5) {
        vec2 sampleUV = uv;
        if(metrics.y>0.) {
            // Extrapolated fragments use the edge colour, even on a repeating picture.
            vec2 dx=dFdx(localPosition), dy=dFdy(localPosition);
            vec2 slope=(dx*dFdx(uv)+dy*dFdy(uv))/max(dx*dx+dy*dy,vec2(1e-12));
            vec2 inset=min(effects.zw*.5,vec2(.001));
            sampleUV+=slope*(clamp(localPosition,inset,effects.zw-inset)-localPosition);
        }
        vec2 p=metrics.w>.5 ? mix(rect.xy,rect.zw,fract(sampleUV)) : sampleUV;
        // The sliced UVs stretch independently, but the sampling footprint follows the borders.
        if(metrics.z<0)
            outputColor=textureGrad(image,p,dFdx(borderUV),dFdy(borderUV))*c;
        else
            outputColor=texture(image,p)*c;
        if(metrics.y>0.)
            outputColor=shaped(outputColor);
    } else {
        float range=msdfScreenPixelRange(uv,vec2(textureSize(image,0)),metrics.x);
        float pixelsPerEm=range*metrics.y/metrics.x;
        vec4 distance=texture(image,clamp(uv,inner().xy,inner().zw));
        float fill=msdfCoverage(distance,range);
        if(any(lessThan(uv,rect.xy)) || any(greaterThan(uv,rect.zw))) fill=0;
        distance.a=sdf(uv);
        float edge=effects.x>0 ? msdfOutline(distance,range,effects.x*pixelsPerEm) : 0;
        float shade=tint(shadow).a>0 ? shadowAt(uv-effects.zw*metrics.y/vec2(textureSize(image,0)),range,effects.y) : 0;
        vec4 o=tint(outline), s=tint(shadow);
        float fa=fill*c.a, oa=edge*o.a*(1-fa), sa=shade*s.a*(1-fa)*(1-edge*o.a), a=fa+oa+sa;
        outputColor=vec4(a>0 ? (c.rgb*fa+o.rgb*oa+s.rgb*sa)/a : vec3(0),a*metrics.w);
    }
    if(outputColor.a<=.001) discard;
})";
        // The widgets that draw their Texture; without one, a plain colour.
        bool Pictured(UIWidgetType type)
        {
            return type == UIWidgetType::Panel || type == UIWidgetType::Image || UIInteractive(type);
        }
        template<class F>
        void Walk(const std::vector<UIRuntimeWidget>& nodes, F&& f)
        {
            for (auto& w : nodes)
            {
                f(w);
                Walk(w.Children, f);
            }
        }
    } // namespace
    bool
    UIRenderer::Prepare(std::vector<ViewUI>& uis, RenderAssetCache* assets, glm::uvec2 viewport, StaticPreview* preview)
    {
        bool complete = true;
        m_Stats       = {};
        if (!m_White)
        {
            uint32_t pixel = 0xffffffff;
            // Use the renderer device, including standalone GPU fixtures.
            RH::TextureDesc d;
            d.Width = d.Height = 1;
            d.Usage            = RH::TextureUsage::Sampled | RH::TextureUsage::CopyDestination;
            m_White            = m_Renderer.GetDevice()->CreateTexture(d);
            auto staging =
                m_Renderer.GetDevice()->CreateBuffer({4, RH::BufferUsage::CopySource, RH::MemoryUsage::Upload});
            staging->Write(0, &pixel, 4);
            auto commands = m_Renderer.GetDevice()->CreateCommandList();
            commands->CopyBufferToTextureRegion(staging, 0, m_White, 0, 0, 1, 1);
            m_Renderer.GetDevice()->Submit(commands);
            m_WhiteSampler = m_Renderer.GetDevice()->CreateSampler({});
        }
        auto fontsByID = [&](AssetID id) -> Ref<const FontAsset> {
            if (preview)
                preview->Dependencies.insert(id);
            if (!assets)
            {
                complete &= !preview;
                return {};
            }
            auto s = assets->GetAssetManager().Request<FontAsset>(id);
            complete &= preview ? s.IsReady() : s.State != AssetLoadState::Loading;
            return s.IsReady() ? s.Asset : Ref<const FontAsset>();
        };
        auto& fonts = FontSystem::Default();
        fonts.SetResolver(fontsByID);
        struct ResetFontResolver
        {
            FontSystem& Fonts;
            ~ResetFontResolver() { Fonts.SetResolver({}); }
        } resetResolver {fonts};
        for (auto& ui : uis)
        {
            if (!ui.Instance)
            {
                complete = false;
                continue;
            }
            if (!preview && std::holds_alternative<AssetError>(ui.Instance->Refresh()))
                complete = false;
            if (!ui.Instance->Data())
                continue;
            ui.Instance->Update(
                ui.Screen ? glm::vec2(viewport) : ui.Instance->Data()->ReferenceResolution, &fonts, fontsByID);
            if (preview)
            {
                ui.Instance->ApplyStaticVisualState(preview->Override);
                ui.Instance->Update(ui.Screen ? glm::vec2(viewport) : ui.Instance->Data()->ReferenceResolution, &fonts, fontsByID);
            }
            Walk(ui.Instance->Widgets(), [&](const auto& w) {
                if (w.Visible && Pictured(w.Data.Type) && assets && !preview)
                {
                    auto id = w.HasVisualTexture ? w.VisualTexture :
                                                   AssetID::FromString(UIProperty<std::string>(w.Data, "Texture", ""));
                    if (id.IsValid())
                        complete &=
                            assets->GetAssetManager().Request<TextureAsset>(id).State != AssetLoadState::Loading;
                }
                for (auto& q : w.Text.Glyphs)
                    if (!m_Atlases.count(q.Font.get()))
                        m_Atlases[q.Font.get()] = std::make_unique<GpuFontAtlas>(m_Renderer.GetDevice(), q.Font);
            });
        }
        fonts.Rasterize(16);
        for (auto& [font, atlas] : m_Atlases)
            atlas->Flush();
        for (auto& ui : uis)
        {
            if (!ui.Instance || !ui.Instance->Data())
                continue;
            ui.Instance->Update(
                ui.Screen ? glm::vec2(viewport) : ui.Instance->Data()->ReferenceResolution, &fonts, fontsByID);
            Walk(ui.Instance->Widgets(), [&](const auto& w) {
                if (w.Visible)
                    for (auto& q : w.Text.Glyphs)
                    {
                        const bool ready = q.Ready || q.Position.x == q.Position.z || q.Position.y == q.Position.w;
                        complete &= ready;
                        if (preview)
                            preview->PendingGlyphs |= !ready;
                    }
            });
            complete &= Build(ui, assets, preview);
        }
        for (auto it = m_Geometry.begin(); it != m_Geometry.end();)
            if (it->second.Instance.expired())
                it = m_Geometry.erase(it);
            else
                ++it;
        return complete;
    }
    bool UIRenderer::Build(const ViewUI& ui, RenderAssetCache* assets, StaticPreview* preview)
    {
        bool     complete = true;
        Geometry g;
        g.Instance = ui.Instance;
        std::vector<Vertex>                                 vertices;
        std::map<const Texture2D*, RH::Handle<RH::Sampler>> samplers;
        // Pictures reuse text effect fields, so shapes need neither extra attributes nor a batch key.
        glm::vec4  shapeBox(0), radii(0), stroke(0);
        float      width    = 0;
        const auto setShape = [&](const UIShape& shape, glm::vec2 origin, glm::vec2 size) {
            shapeBox = {origin, size};
            radii    = shape.Radii(size, ui.Instance->PixelScale());
            width    = shape.BorderWidth * ui.Instance->PixelScale();
            stroke   = shape.BorderColor;
        };
        auto quad = [&](const UIRuntimeWidget&  w,
                        glm::vec4               box,
                        glm::vec4               uv,
                        glm::vec4               color,
                        RH::Handle<RH::Texture> texture,
                        RH::Handle<RH::Sampler> sampler,
                        glm::vec4               uvBounds,
                        glm::vec4               metrics = glm::vec4(0),
                        glm::vec4               outline = glm::vec4(0),
                        glm::vec4               shadow  = glm::vec4(0),
                        glm::vec4               effects = glm::vec4(0),
                        glm::bvec4 outside = glm::bvec4(true)) {
            auto clip = w.Clip;
            if (w.Data.Type == UIWidgetType::InputField)
                clip = {glm::max(glm::vec2(clip), glm::vec2(w.Bounds)),
                        glm::min(glm::vec2(clip.z, clip.w), glm::vec2(w.Bounds.z, w.Bounds.w))};
            if ((w.Opacity <= 0 && (width > 0 || radii != glm::vec4(0))) || !texture || box.x == box.z ||
                box.y == box.w || clip.z <= clip.x || clip.w <= clip.y)
                return;
            if (g.Batches.empty() || g.Batches.back().Texture != texture || g.Batches.back().Sampler != sampler ||
                g.Batches.back().Clip != clip)
                g.Batches.push_back({texture, sampler, clip, uint32_t(vertices.size()), 0});
            const auto footprint = glm::vec2(metrics);
            const bool shaped    = width > 0 || radii != glm::vec4(0);
            if (shaped)
            {
                // Leave room for the outer half of the antialias ramp. Extend only outside edges of slices.
                const glm::vec2 slope =
                    (glm::vec2(uv.z, uv.w) - glm::vec2(uv)) / (glm::vec2(box.z, box.w) - glm::vec2(box));
                for (int axis = 0; axis < 2; ++axis)
                {
                    const float pad =
                        (ui.Screen ? 1.f : 2.f) / std::max(.001f, glm::length(glm::vec2(ui.Screen ? ui.Transform * w.Transform[axis] : w.Transform[axis])));
                    if (outside[axis])
                    {
                        box[axis] -= pad;
                        uv[axis] -= pad * slope[axis];
                    }
                    if (outside[axis + 2])
                    {
                        box[axis + 2] += pad;
                        uv[axis + 2] += pad * slope[axis];
                    }
                }
                metrics.x = width;
                metrics.y = w.Opacity;
                outline   = radii;
                shadow    = stroke;
            }
            else if (metrics.z > .5f)
                metrics.w = w.Opacity; // Apply inherited opacity after composing text fill/effects.
            else
            {
                metrics.y = 0;
                color.a *= w.Opacity;
            }
            const glm::vec2 pos[] = {{box.x, box.y}, {box.z, box.y}, {box.z, box.w}, {box.x, box.w}};
            const glm::vec2 tex[] = {{uv.x, uv.y}, {uv.z, uv.y}, {uv.z, uv.w}, {uv.x, uv.w}};
            for (int i : {0, 1, 2, 2, 3, 0})
                vertices.push_back(
                    {glm::vec2(w.Transform * glm::vec4(pos[i], 0, 1)),
                     tex[i],
                     color,
                     metrics.z < 0 ? glm::vec4(pos[i] * footprint, 0, 0) : uvBounds,
                     metrics,
                     outline,
                     shadow,
                     shaped ? glm::vec4(pos[i] - glm::vec2(shapeBox), shapeBox.z, shapeBox.w) : effects});
            g.Batches.back().Count += 6;
            ++m_Stats.Quads;
        };
        Walk(ui.Instance->Widgets(), [&](const auto& w) {
            if (!w.Visible)
                return;
            const auto& p = w.Data.Properties;
            const bool  pictured = Pictured(w.Data.Type), panel = w.Data.Type == UIWidgetType::Panel;
            const auto  id       = !pictured          ? AssetID() :
                                   w.HasVisualTexture ? w.VisualTexture :
                                                        AssetID::FromString(UIProperty<std::string>(w.Data, "Texture", ""));
            const auto shape = pictured && w.VisualState.empty() ? UIShape::Read(p) : w.Shape;
            if (panel && !id.IsValid())
            {
                auto c = w.Styled ? w.Tint : UIVec4(p["BackgroundColor"]) * w.Tint;
                setShape(shape, {}, w.Size);
                if (c.a > 0 || width > 0)
                    quad(w, {0, 0, w.Size.x, w.Size.y}, {0, 0, 1, 1}, c, m_White, m_WhiteSampler, {});
            }
            else if (pictured)
            {
                const bool trackTexture = preview && id.IsValid();
                const bool ready =
                    trackTexture && assets && assets->GetAssetManager().Request<TextureAsset>(id).IsReady();
                auto image = assets && id.IsValid() ? assets->GetTexture(id) : Ref<Texture2D>();
                if (trackTexture)
                {
                    preview->Dependencies.insert(id);
                    complete &= ready && bool(image);
                    if (ready && assets->IsStreamingTextures())
                        preview->StreamedTextures[id] = assets->GetStreamedTextureResource(id);
                }
                auto texture = image ? image->GetResource() : m_White;
                auto sampler = m_WhiteSampler;
                if (image)
                {
                    auto& cached = samplers[image.get()];
                    if (!cached)
                        cached = m_Renderer.GetDevice()->CreateSampler(image->GetSampling());
                    sampler = cached;
                }
                glm::vec2  texSize = image ? glm::vec2(image->GetWidth(), image->GetHeight()) : glm::vec2(1);
                auto       uv      = UIVec4(p["UVRect"], {0, 0, 1, 1});
                const auto color   = w.Styled ? w.Tint : UIVec4(p[panel ? "BackgroundColor" : "Color"], glm::vec4(1)) * w.Tint;
                auto       mode    = UIProperty<std::string>(w.Data, "DrawMode", "Simple");
                std::swap(uv.y, uv.w); // Image UVRect is min/max in the engine bottom-left texture convention.
                glm::vec2 origin(0), endPoint = w.Size,
                                     source = texSize * glm::abs(glm::vec2(uv.z - uv.x, uv.w - uv.y));
                if (UIProperty<bool>(w.Data, "PreserveAspect", false) && source.x > 0 && source.y > 0)
                {
                    auto size = source * std::min(w.Size.x / source.x, w.Size.y / source.y);
                    origin    = (w.Size - size) * .5f;
                    endPoint  = origin + size;
                }
                setShape(shape, origin, endPoint - origin);
                if (mode == "Sliced")
                {
                    auto  b  = glm::max(UIVec4(p["Borders"]), glm::vec4(0));
                    float sx = b.x + b.z > source.x ? source.x / std::max(.001f, b.x + b.z) : 1,
                          sy = b.y + b.w > source.y ? source.y / std::max(.001f, b.y + b.w) : 1;
                    b *= glm::vec4(sx, sy, sx, sy);
                    auto  border = b * ui.Instance->PixelScale();
                    float fx     = std::min(1.f, (endPoint.x - origin.x) / std::max(.001f, border.x + border.z)),
                          fy     = std::min(1.f, (endPoint.y - origin.y) / std::max(.001f, border.y + border.w));
                    float x[]    = {origin.x, origin.x + border.x * fx, endPoint.x - border.z * fx, endPoint.x},
                          y[]    = {origin.y, origin.y + border.y * fy, endPoint.y - border.w * fy, endPoint.y};
                    float u[]    = {uv.x,
                                    uv.x + (uv.z - uv.x) * b.x / std::max(.001f, source.x),
                                    uv.z - (uv.z - uv.x) * b.z / std::max(.001f, source.x),
                                    uv.z};
                    float v[]    = {uv.y,
                                    uv.y + (uv.w - uv.y) * b.y / std::max(.001f, source.y),
                                    uv.w - (uv.w - uv.y) * b.w / std::max(.001f, source.y),
                                    uv.w};
                    // A borderless axis scales the entire source region to the drawn extent.
                    auto scale = ui.Instance->PixelScale() * glm::vec2(fx, fy);
                    if (b.x + b.z == 0 && source.x > 0)
                        scale.x = (x[3] - x[0]) / source.x;
                    if (b.y + b.w == 0 && source.y > 0)
                        scale.y = (y[3] - y[0]) / source.y;
                    const auto borderUV = scale.x > 0 && scale.y > 0 ? 1.f / (texSize * scale) : glm::vec2(0);
                    for (int j = 0; j < 3; ++j)
                        for (int i = 0; i < 3; ++i)
                            quad(w,
                                 {x[i], y[j], x[i + 1], y[j + 1]},
                                 {u[i], v[j], u[i + 1], v[j + 1]},
                                 color,
                                 texture,
                                 sampler,
                                 uv,
                                 {borderUV, -1, 0}, {}, {}, {},
                                 {i == 0 || (i == 1 && b.x == 0), j == 0 || (j == 1 && b.y == 0),
                                  i == 2 || (i == 1 && b.z == 0), j == 2 || (j == 1 && b.w == 0)});
                }
                else if (mode == "Tiled")
                {
                    auto repeat = (endPoint - origin) / glm::max(source * ui.Instance->PixelScale(), glm::vec2(.001f));
                    quad(w, {origin, endPoint}, {0, 0, repeat.x, repeat.y}, color, texture, sampler, uv, {0, 0, 0, 1});
                }
                else
                    quad(w, {origin, endPoint}, uv, color, texture, sampler, uv);
            }
            width = 0;
            radii = glm::vec4(0);
            if (w.Data.Type == UIWidgetType::Text || w.Data.Type == UIWidgetType::InputField)
            {
                auto style = UITextStyle(w.Data, ui.Instance->PixelScale());
                if (w.Styled)
                    style.Color = w.TextTint;
                else
                    style.Color *= w.Tint;
                if (w.Data.Type == UIWidgetType::InputField && w.Anchor != w.Caret)
                {
                    auto lo = std::min(w.Anchor, w.Caret), hi = std::max(w.Anchor, w.Caret);
                    for (size_t i = 1; i < w.Text.Carets.size(); ++i)
                    {
                        auto a = w.Text.Carets[i - 1], b = w.Text.Carets[i];
                        if (a.Byte < lo || a.Byte >= hi || a.Line != b.Line)
                            continue;
                        auto start = a.Position - w.TextScroll, end = b.Position - w.TextScroll;
                        quad(w,
                             {start.x, start.y - w.Text.SizeUsed, end.x, end.y + w.Text.SizeUsed * .2f},
                             {0, 0, 1, 1},
                             {.2f, .45f, .9f, .45f},
                             m_White,
                             m_WhiteSampler,
                             {});
                    }
                }
                for (auto& q : w.Text.Glyphs)
                {
                    if (!q.Ready || q.Position.x == q.Position.z || q.Position.y == q.Position.w)
                        continue;
                    auto found = m_Atlases.find(q.Font.get());
                    if (found == m_Atlases.end() || q.Page >= found->second->Pages().size())
                        continue;
                    auto& atlas = *found->second;
                    auto  size  = w.Text.SizeUsed;
                    auto  shadow = style.Shadow.Color.a > 0 ? glm::abs(style.Shadow.Offset) + glm::vec2(style.Shadow.Softness) :
                                                              glm::vec2(0);
                    auto  extra  = (shadow + glm::vec2(style.Outline.Width)) * size;
                    float emUV     = float(q.Font->GetData().Settings.GlyphSize) / GlyphAtlas::PageSize;
                    auto  texExtra = extra / std::max(.001f, size) * emUV;
                    quad(w,
                         q.Position + glm::vec4(-extra, extra) - glm::vec4(w.TextScroll, w.TextScroll),
                         q.UV + glm::vec4(-texExtra.x, texExtra.y, texExtra.x, -texExtra.y),
                         style.Color,
                         atlas.Pages()[q.Page],
                         atlas.Sampler(),
                         {q.UV.x, q.UV.w, q.UV.z, q.UV.y},
                         {float(q.Font->GetData().Settings.PixelRange),
                          float(q.Font->GetData().Settings.GlyphSize),
                          1,
                          0},
                         style.Outline.Color,
                         style.Shadow.Color,
                         {style.Outline.Width, style.Shadow.Softness, style.Shadow.Offset});
                }
                if (w.Data.Type == UIWidgetType::InputField && w.CaretVisible)
                {
                    auto p = UICaretPosition(w) - w.TextScroll;
                    quad(w,
                         {p.x, p.y - w.Text.SizeUsed, p.x + 1.5f, p.y + w.Text.SizeUsed * .2f},
                         {0, 0, 1, 1},
                         style.Color,
                         m_White,
                         m_WhiteSampler,
                         {});
                }
            }
        });
        if (!vertices.empty())
        {
            g.Vertices = m_Renderer.GetDevice()->CreateBuffer(
                {vertices.size() * sizeof(Vertex), RH::BufferUsage::Vertex, RH::MemoryUsage::Upload});
            g.Vertices->Write(0, vertices.data(), vertices.size() * sizeof(Vertex));
        }
        m_Stats.Batches += g.Batches.size();
        m_Geometry[ui.Instance.get()] = std::move(g);
        return complete;
    }
    glm::mat4 UIRenderer::ScreenProjection(glm::uvec2 viewport)
    {
        glm::mat4 projection(1);
        projection[0][0] = 2.f / viewport.x;
        projection[1][1] = 2.f / viewport.y;
        projection[3][0] = -1;
        projection[3][1] = -1;
        return projection;
    }
    void UIRenderer::Draw(RH::CommandList&         commands,
                          const ViewUI&            ui,
                          const glm::mat4&         projection,
                          const RH::RenderingDesc& target,
                          glm::uvec2               viewport)
    {
        auto found = m_Geometry.find(ui.Instance.get());
        if (found == m_Geometry.end() || !found->second.Vertices)
            return;
        auto& g      = found->second;
        auto  device = m_Renderer.GetDevice();
        if (!m_Layout)
            m_Layout = device->CreateBindGroupLayout(
                {0, {{0, RH::BindingType::UniformBuffer}, {1, RH::BindingType::CombinedTextureSampler}}});
        RH::PipelineDesc p;
        p.Program         = m_Renderer.GetInternalProgram("UI", VertexSource, FragmentSource);
        p.GroupLayouts    = {m_Layout};
        p.VertexBindings  = {{0, sizeof(Vertex), false}};
        p.Attributes      = {{0, 0, offsetof(Vertex, Position), RH::VertexFormat::Float2},
                             {1, 0, offsetof(Vertex, UV), RH::VertexFormat::Float2},
                             {2, 0, offsetof(Vertex, Color), RH::VertexFormat::Float4},
                             {3, 0, offsetof(Vertex, UVBounds), RH::VertexFormat::Float4},
                             {4, 0, offsetof(Vertex, Metrics), RH::VertexFormat::Float4},
                             {5, 0, offsetof(Vertex, Outline), RH::VertexFormat::Float4},
                             {6, 0, offsetof(Vertex, Shadow), RH::VertexFormat::Float4},
                             {7, 0, offsetof(Vertex, Effects), RH::VertexFormat::Float4}};
        p.Rasterizer.Cull = ui.DoubleSided || ui.Screen ? RH::CullMode::None : RH::CullMode::Back;
        // Canvas +Y points down; mapping it to a world canvas reverses triangle winding.
        p.Rasterizer.Front = RH::FrontFace::Clockwise;
        p.HasDepthStencil  = bool(target.Depth.Target);
        if (p.HasDepthStencil)
            p.DepthStencilFormat = target.Depth.Target->GetDesc().PixelFormat;
        p.DepthStencil.DepthTest    = !ui.Screen && !ui.AlwaysOnTop;
        p.DepthStencil.DepthWrite   = false;
        p.DepthStencil.DepthCompare = RH::CompareOp::LessEqual;
        for (auto& color : target.Colors)
            p.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
        p.Samples = target.Colors[0].Target->GetDesc().Samples;
        p.Blends.resize(p.ColorFormats.size());
        for (auto& b : p.Blends)
        {
            b.Enabled          = true;
            b.SourceColor      = RH::BlendFactor::SourceAlpha;
            b.DestinationColor = RH::BlendFactor::OneMinusSourceAlpha;
            b.SourceAlpha      = RH::BlendFactor::One;
            b.DestinationAlpha = RH::BlendFactor::OneMinusSourceAlpha;
        }
        for (size_t i = 0; i < p.ColorFormats.size(); ++i)
            if (p.ColorFormats[i] == RH::Format::RG8Unorm)
                p.Blends[i].WriteMask = 0;
        commands.BindPipeline(m_Renderer.CachedPipeline(p));
        commands.BindVertexBuffers({{0, g.Vertices, 0}});
        for (auto& b : g.Batches)
        {
            struct Uniform
            {
                glm::mat4 MVP;
                glm::vec4 Clip, Flags;
            } data {projection * ui.Transform, b.Clip, {ui.Screen ? 1.f : 0.f, 0, 0, 0}};
            auto buffer = device->CreateBuffer({sizeof(data), RH::BufferUsage::Uniform, RH::MemoryUsage::Upload});
            buffer->Write(0, &data, sizeof(data));
            commands.BindGroup(device->CreateBindGroup(
                {m_Layout, {{0, buffer, 0, sizeof(data), {}, {}}, {1, {}, 0, 0, b.Texture, b.Sampler}}}));
            glm::vec2 min(0), max(viewport);
            if (ui.Screen)
            {
                const glm::vec2 scale(ui.Transform[0][0], ui.Transform[1][1]);
                min = glm::clamp(glm::floor(glm::vec2(b.Clip) * scale), min, max);
                max = glm::clamp(glm::ceil(glm::vec2(b.Clip.z, b.Clip.w) * scale), min, max);
            }
            commands.SetScissor({int32_t(min.x), int32_t(min.y), uint32_t(max.x - min.x), uint32_t(max.y - min.y)});
            commands.Draw(b.Count, 1, b.First);
        }
        commands.SetScissor({0, 0, viewport.x, viewport.y});
    }
    std::vector<RH::Handle<RH::Texture>> UIRenderer::Textures() const
    {
        std::vector<RH::Handle<RH::Texture>> out;
        for (auto& [key, g] : m_Geometry)
            for (auto& b : g.Batches)
                if (std::find(out.begin(), out.end(), b.Texture) == out.end())
                    out.push_back(b.Texture);
        return out;
    }
} // namespace Kans
