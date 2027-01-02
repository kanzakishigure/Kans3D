#include "kspch.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "SpriteLayout.h"
#include "Kans3D/Renderer/2D/UIRenderer.h"
#include <glm/gtc/matrix_transform.hpp>
#include "Kans3D/Asset/Runtime/EngineShaderText.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/Shading/Library/ShaderFamily.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/UI/UICaret.h"
namespace Kans
{
    namespace RH = RenderHardware;
    namespace
    {
        const char* BlurVertex   = R"(#version 450
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2 - 1, 0, 1);
})";
        const char* BlurFragment = R"(#version 450
layout(set=0,binding=0,std140) uniform Blur {
    mat4 local;
    vec4 radii;
    vec4 shape;
    vec4 clip;
    vec4 direction;
} u;
layout(set=0,binding=1) uniform sampler2D original;
layout(set=0,binding=2) uniform sampler2D source;
layout(location=0) out vec4 color;
// The detached picture HUD contains premultiplied UI only. Supply the game
// behind it while taking horizontal taps, without moving the HUD itself.
vec4 backdrop(vec4 hud, vec4 game) {
    game.rgb = mix(game.rgb/12.92,pow((game.rgb+.055)/1.055,vec3(2.4)),greaterThan(game.rgb,vec3(.04045)));
    return hud + (1.-hud.a)*game;
}
vec4 tap(ivec2 p) {
    vec4 hud = texelFetch(source,p,0);
    return u.direction.z > 0. ? backdrop(hud,texelFetch(original,p,0)) : hud;
}
vec4 filteredTap(vec2 uv) {
    vec4 hud = textureLod(source,uv,0.);
    return u.direction.z > 0. ? backdrop(hud,textureLod(original,uv,0.)) : hud;
}
float arc(vec2 p, float r) {
    vec2 q = vec2(r) - p;
    return length(max(q,vec2(0))) + min(max(q.x,q.y),0.) - r;
}
void main() {
    vec2 point = gl_FragCoord.xy;
    float coverage = 1.;
    if (u.direction.y != 0.) {
        vec2 p = (u.local * vec4(point,0,1)).xy;
        vec2 q = u.shape.xy - p;
        float d = max(max(arc(p,u.radii.x),arc(vec2(q.x,p.y),u.radii.y)),
                      max(arc(q,u.radii.z),arc(vec2(p.x,q.y),u.radii.w)));
        float pixel = max(length(vec2(dFdx(d),dFdy(d))),.00001);
        coverage = clamp(.5 - d/pixel,0.,1.) * clamp(u.shape.z,0.,1.);
        if (coverage == 0. || any(lessThan(point,u.clip.xy)) || any(greaterThanEqual(point,u.clip.zw)))
            discard;
    }
    ivec2 last = textureSize(source,0) - 1;
    ivec2 pos = ivec2(point);
    int r = int(min(32., u.shape.w));
    float sigma = max(.5,u.shape.w/3.);
    vec4 sum = tap(pos);
    float total = 1.;
    for (int i=1; i<=r; ++i) {
        float distancePixels = float(i) * (u.shape.w / float(r));
        float weight = exp(-distancePixels*distancePixels/(2.*sigma*sigma));
        if (u.shape.w <= 32.) {
            ivec2 offset = i * ivec2(u.direction.xy);
            sum += weight * (tap(min(pos+offset,last)) +
                             tap(max(pos-offset,ivec2(0))));
        } else {
            vec2 offset = distancePixels * u.direction.xy;
            vec2 extent = vec2(last) + 1.;
            sum += weight * (filteredTap(min(point+offset,extent-.5)/extent) +
                             filteredTap(max(point-offset,vec2(.5))/extent));
        }
        total += 2.*weight;
    }
    color = mix(texelFetch(original,pos,0),sum/total,coverage);
})";
        // The widgets that draw their Texture; without one, a plain colour.
        bool Pictured(UIWidgetType type)
        {
            return type == UIWidgetType::BackgroundBlur || type == UIWidgetType::Panel || type == UIWidgetType::Image ||
                   UIInteractive(type) || type == UIWidgetType::ProgressBar;
        }
        template<class F>
        void Walk(const std::vector<UIRuntimeWidget>& nodes, F&& f)
        {
            for (auto& w : nodes)
            {
                f(w);
                if (w.Visible && w.List && !w.Captions.empty())
                    Walk(w.Captions, f);
                Walk(w.Children, f);
                if (w.Visible && !w.List && !w.Captions.empty())
                    Walk(w.Captions, f);
            }
        }
        template<class F>
        void Walk(const UIInstance& instance, F&& visitor)
        {
            Walk(instance.Widgets(), visitor);
            Walk(instance.Overlay(), visitor);
        }
    } // namespace
    bool UIRenderer::Prepare(std::vector<ViewUI>& uis,
                             RenderAssetCache*    assets,
                             glm::uvec2           viewport,
                             StaticPreview*       preview,
                             float                time)
    {
        m_Time        = time;
        bool complete = true;
        bool hasGlyphs = false;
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
            m_WhiteSampler = m_Samplers.Get(*m_Renderer.GetDevice(), {});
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
            if (assets)
                ui.Instance->SetTableAssets(&assets->GetAssetManager());
            if (!preview && std::holds_alternative<AssetError>(ui.Instance->Refresh()))
                complete = false;
            if (!ui.Instance->Data())
                continue;
            ui.Instance->Update(ui.Screen ? glm::vec2(ui.CanvasSize.x ? ui.CanvasSize : viewport) :
                                            ui.Instance->Data()->ReferenceResolution,
                                &fonts,
                                fontsByID);
            if (preview)
            {
                ui.Instance->ApplyStaticVisualState(preview->Override);
                ui.Instance->Update(ui.Screen ? glm::vec2(ui.CanvasSize.x ? ui.CanvasSize : viewport) :
                                                ui.Instance->Data()->ReferenceResolution,
                                    &fonts,
                                    fontsByID);
            }
            Walk(*ui.Instance, [&](const auto& w) {
                if (preview && assets)
                {
                    auto table = AssetID::FromString(UIProperty<std::string>(w.Data, "StringTable", ""));
                    if (table.IsValid())
                    {
                        preview->Dependencies.insert(table);
                        if (!EditedStringTable(table))
                            complete &= assets->GetAssetManager().Request<StringTableAsset>(table).IsReady();
                    }
                }
                hasGlyphs |= !w.Text.Glyphs.empty();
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
            if (hasGlyphs)
            {
                ui.Instance->Update(ui.Screen ? glm::vec2(ui.CanvasSize.x ? ui.CanvasSize : viewport) :
                                                ui.Instance->Data()->ReferenceResolution,
                                    &fonts,
                                    fontsByID);
                Walk(*ui.Instance, [&](const auto& w) {
                    if (w.Visible)
                        for (auto& q : w.Text.Glyphs)
                        {
                            const bool ready = q.Ready || q.Position.x == q.Position.z || q.Position.y == q.Position.w;
                            complete &= ready;
                            if (preview)
                                preview->PendingGlyphs |= !ready;
                        }
                });
            }
            complete &= Build(ui, assets, preview, viewport);
        }
        for (auto it = m_Geometry.begin(); it != m_Geometry.end();)
            if (it->second.Instance.expired())
                it = m_Geometry.erase(it);
            else
                ++it;
        return complete;
    }
    bool UIRenderer::Build(const ViewUI& ui, RenderAssetCache* assets, StaticPreview* preview, glm::uvec2 viewport)
    {
        const auto revision = ui.Instance->RenderRevision();
        const auto changes  = assets ? assets->GetAssetManager().GetChangeRevision() : 0;
        const auto samplers = assets ? assets->GetMaterialSamplerRevision() : 0;
        auto       previous = m_Geometry.find(ui.Instance.get());
        const Geometry*   reuse    = nullptr;
        std::set<AssetID> stale;
        if (!preview && !ui.LayerColour && previous != m_Geometry.end())
        {
            const auto& cached = previous->second;
            if (cached.Instance.lock() == ui.Instance && cached.PromptRevision == ui.Instance->PromptRevision() &&
                cached.Assets == assets && cached.SamplerRevision == samplers && cached.Screen == ui.Screen &&
                cached.Transform == ui.Transform && cached.Viewport == viewport && cached.PriorBlurs == m_Stats.Blurs)
            {
                // The lookup also renews streaming demand and schedules render textures.
                // Complete widget ranges survive a pending image in a neighbouring widget.
                if (!cached.Ranges.empty())
                    reuse = &cached;
                if (cached.AssetRevision != changes)
                    for (auto id : cached.Pictures)
                        if (!cached.Textures.count(id) || !cached.Textures.at(id))
                            stale.insert(id);
                for (const auto& [id, resource] : cached.Textures)
                    if (assets->GetTextureResource(id) != resource)
                        stale.insert(id);
                if (cached.AssetRevision == changes)
                    for (const auto& batch : cached.Batches)
                    {
                        if (!batch.Draw || !batch.Draw->RuntimeMaterial.IsValid())
                            continue;
                        auto& draw     = *batch.Draw;
                        auto  material = assets->GetAssetManager().GetLoaded<MaterialDataAsset>(draw.RuntimeMaterial);
                        if (!material || material->ParameterRevision == draw.Revision)
                            continue;
                        auto shader = assets->GetShader(material->GetData().Shader);
                        auto base   = assets->GetMaterialBindings(draw.RuntimeMaterial);
                        if (!shader || !base)
                        {
                            stale.insert(draw.RuntimeMaterial);
                            continue;
                        }
                        auto current = assets->GetInstanceMaterialBindings(*base, draw.Overrides);
                        bool ready   = false;
                        auto group   = assets->GetMaterialGroup(*shader, *current, &ready);
                        if (!ready || !group)
                        {
                            stale.insert(draw.RuntimeMaterial);
                            continue;
                        }
                        draw.Group    = group;
                        draw.Images   = current->Images;
                        draw.Revision = material->ParameterRevision;
                    }
                if (cached.Reusable && cached.Revision == revision && cached.AssetRevision == changes && stale.empty())
                {
                    m_Stats.Quads += cached.Quads;
                    m_Stats.Batches += cached.Batches.size();
                    m_Stats.Blurs += cached.Blurs.size();
                    return true;
                }
            }
        }
        ++m_Stats.Builds;
        auto     start    = m_Stats.Quads;
        bool     complete = true;
        Geometry g;
        g.Instance = ui.Instance;
        g.Revision        = revision;
        g.PromptRevision  = ui.Instance->PromptRevision();
        g.Assets          = assets;
        g.AssetRevision   = changes;
        g.SamplerRevision = samplers;
        g.Screen          = ui.Screen;
        g.Transform       = ui.Transform;
        g.Viewport        = viewport;
        g.PriorBlurs      = m_Stats.Blurs;
        const auto registry      = assets ? assets->GetAssetManager().GetRegistry() : nullptr;
        auto       resolveSprite = [&](AssetID& id) -> Ref<const SpriteAsset> {
            if (!registry || !id.IsValid())
                return {};
            auto& manager = assets->GetAssetManager();
            auto  record  = registry->Find(id, manager.GetTarget());
            if (id.IsRuntime() ? !manager.GetLoaded<SpriteAsset>(id) :
                                 !record || record->Metadata.Type != AssetType::Sprite)
                return {};
            if (preview)
                preview->Dependencies.insert(id);
            // Keep the frame in its widget range, separate from the underlying GPU texture.
            if (!preview)
                g.Pictures.push_back(id);
            auto frame = manager.Request<SpriteAsset>(id);
            complete &= frame.State != AssetLoadState::Loading;
            id = frame.IsReady() ? frame.Asset->Texture : AssetID {};
            return frame.Asset;
        };
        auto picture      = [&](AssetID id) {
            auto image = assets->GetTexture(id);
            if (!preview)
            {
                if (!image)
                    complete &= assets->GetAssetManager().Request<TextureAsset>(id).State != AssetLoadState::Loading;
                g.Pictures.push_back(id);
                g.Textures[id] = image ? image->GetResource() : nullptr;
            }
            return image;
        };
        auto& extra    = g.CPUParameters;
        auto& vertices = g.CPUVertices;
        if (reuse)
        {
            vertices.reserve(reuse->CPUVertices.size());
            extra.reserve(reuse->CPUParameters.size());
            g.Ranges.reserve(reuse->Ranges.size());
            g.Pictures.reserve(reuse->Pictures.size());
        }
        const bool                    reuseMaterials = reuse && reuse->AssetRevision == changes && stale.empty();
        std::shared_ptr<MaterialDraw> draw;
        auto&                         shared  = g.Shared;
        const auto resolve = [&](const UIRuntimeWidget& w) -> std::shared_ptr<MaterialDraw> {
            const auto id = w.Material();
            if (!assets || (!id.IsValid() && !(preview && preview->Shader)))
                return {};
            if (!w.EffectiveParameters() && reuseMaterials && reuse->Shared.count(id))
            {
                const auto& cached = reuse->Shared.at(id);
                for (auto texture : cached->Textures)
                    g.Textures.emplace(texture, reuse->Textures.at(texture));
                return shared[id] = cached;
            }
            if (!w.EffectiveParameters() && shared.count(id))
                return shared.at(id);
            if (preview && id.IsValid())
                preview->Dependencies.insert(id);
            const auto fallback = [&](bool pending, const char* reason) -> std::shared_ptr<MaterialDraw> {
                complete = false;
                if (!pending && m_Warned.insert(id).second && Log::GetCoreLogger())
                    CORE_WARN("UI material {} ignored: {}", id.ToString(), reason);
                return {};
            };
            const GpuShader*           shader   = preview ? preview->Shader : nullptr;
            const GpuMaterialBindings* bindings = preview ? preview->Bindings : nullptr;
            if (!shader)
            {
                auto status = assets->GetAssetManager().Request<MaterialDataAsset>(id);
                if (!status.IsReady())
                    return fallback(status.State == AssetLoadState::Loading, "material unavailable");
                const auto program = status.Asset->GetData().Shader;
                if (!program.IsValid())
                    return fallback(false, "Standard is not a UI shader");
                if (preview)
                    preview->Dependencies.insert(program);
                shader = assets->GetShader(program);
                if (!shader)
                    return fallback(assets->GetAssetManager().Request<ShaderDataAsset>(program).State ==
                                        AssetLoadState::Loading,
                                    "shader unavailable");
                if (shader->Domain != ShaderDomain::UI)
                    return fallback(false, "widget requires a UI shader");
                bindings = assets->GetMaterialBindings(id);
                if (!bindings || bindings->Shader != program)
                    return fallback(false, "invalid UI bindings");
            }
            if (!bindings)
                return fallback(false, "widget requires a UI shader");
            if (w.EffectiveParameters())
            {
                w.ValidatePendingParameters(*shader->Source());
                for (auto& parameter : *w.EffectiveParameters())
                    parameter.Resolved = std::any_of(
                        bindings->ParameterSlots.begin(), bindings->ParameterSlots.end(), [&](const auto& slot) {
                            return slot.Name == parameter.Parameter &&
                                   (!parameter.Width || slot.Components == parameter.Width);
                        });
                bindings = assets->GetInstanceMaterialBindings(*bindings, w.EffectiveParameters());
            }
            bool ready = false;
            auto group = assets->GetMaterialGroup(*shader, *bindings, &ready);
            for (const auto& entry : bindings->Textures)
            {
                if (!preview && entry.second.IsValid())
                    g.Textures[entry.second] = assets->GetTextureResource(entry.second);
                if (preview)
                {
                    preview->Dependencies.insert(entry.second);
                    if (assets->IsStreamingTextures())
                        preview->StreamedTextures[entry.second] = assets->GetStreamedTextureResource(entry.second);
                }
                if (!ready &&
                    assets->GetAssetManager().Request<TextureAsset>(entry.second).State == AssetLoadState::Failed)
                    return fallback(false, "material texture unavailable");
            }
            if (!ready || !group)
                return fallback(!ready, "invalid material group");
            m_Warned.erase(id);
            auto result = std::make_shared<MaterialDraw>(MaterialDraw {preview && ReadsUITime(*shader->Source()),
                                                                                          {},
                                                                       shader->Program,
                                                                       shader->EngineLayout,
                                                                       shader->MaterialLayout,
                                                                       group,
                                                                       bindings->Images});
            if (!preview && id.IsRuntime())
            {
                result->RuntimeMaterial = id;
                result->Overrides       = w.EffectiveParameters();
                result->Revision        = assets->GetAssetManager().GetLoaded<MaterialDataAsset>(id)->ParameterRevision;
            }
            for (const auto& entry : bindings->Textures)
                if (entry.second.IsValid())
                    result->Textures.push_back(entry.second);
            if (!w.EffectiveParameters())
                shared[id] = result;
            return result;
        };
        auto batch = [&](const auto&                          texture,
                         const auto&                          sampler,
                         glm::vec4                            clip,
                         const std::shared_ptr<MaterialDraw>& material,
                         uint32_t                             first,
                         uint32_t                             count) {
            if (g.Batches.empty() || (!g.Blurs.empty() && g.Blurs.back().Before == g.Batches.size()) ||
                g.Batches.back().Texture != texture || g.Batches.back().Sampler != sampler ||
                g.Batches.back().Clip != clip || g.Batches.back().Draw != material)
                g.Batches.push_back({texture, sampler, clip, first, 0, material});
            g.Batches.back().Count += count;
        };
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
            if (preview && draw)
                preview->ReadsTime |= draw->ReadsTime;
            batch(texture, sampler, clip, draw, uint32_t(vertices.size()), 6);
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
            if (draw)
            {
                extra.resize(vertices.size());
                for (int i : {0, 1, 2, 2, 3, 0})
                    extra.push_back({glm::vec4(pos[i], w.Size), w.StateProgress});
            }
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
            ++m_Stats.Quads;
        };
        Walk(*ui.Instance, [&](const auto& w) {
            if (!w.Visible)
                return;
            const size_t first = vertices.size(), pictures = g.Pictures.size();
            const bool   cacheable = !preview && !ui.LayerColour && w.GeometryToken &&
                                     w.Data.Type != UIWidgetType::BackgroundBlur;
            if (reuse && cacheable && (!w.Material().IsValid() || reuseMaterials))
            {
                auto it = reuse->Ranges.find(w.GeometryToken);
                if (it != reuse->Ranges.end())
                {
                    const auto& range = it->second;
                    auto        begin = reuse->Pictures.begin() + range.TextureStart;
                    auto        end   = begin + range.TextureCount;
                    if (stale.empty() || std::none_of(begin, end, [&](AssetID id) { return stale.count(id); }))
                    {
                        for (auto at = begin; at != end; ++at)
                            if (auto image = reuse->Textures.find(*at); image != reuse->Textures.end())
                                g.Textures.try_emplace(*at, image->second);
                        g.Pictures.insert(g.Pictures.end(), begin, end);
                        g.Ranges.emplace(w.GeometryToken,
                                         WidgetRange {first, range.Count, pictures, range.TextureCount});
                        if (!range.Count)
                            return;
                        const size_t stop   = range.First + range.Count;
                        auto         source = reuse->CPUVertices.begin() + range.First;
                        vertices.insert(vertices.end(), source, source + range.Count);
                        m_Stats.Quads += range.Count / 6;
                        // A batch can straddle either boundary. Copy only this widget's portion and
                        // merge again in current paint order, including the barrier after a blur.
                        auto run = std::lower_bound(
                            reuse->Batches.begin(),
                            reuse->Batches.end(),
                            range.First,
                            [](const Batch& b, size_t offset) { return size_t(b.First) + b.Count <= offset; });
                        for (; run != reuse->Batches.end() && run->First < stop; ++run)
                        {
                            auto from = std::max<size_t>(range.First, run->First);
                            auto to   = std::min<size_t>(stop, size_t(run->First) + run->Count);
                            auto dest = first + (from - range.First);
                            batch(
                                run->Texture, run->Sampler, run->Clip, run->Draw, uint32_t(dest), uint32_t(to - from));
                            if (run->Draw)
                            {
                                extra.resize(dest);
                                extra.insert(extra.end(),
                                             reuse->CPUParameters.begin() + from,
                                             reuse->CPUParameters.begin() + to);
                                if (!w.EffectiveParameters())
                                    shared[w.Material()] = run->Draw;
                            }
                        }
                        return;
                    }
                }
            }
            ++m_Stats.WidgetsBuilt;
            const bool  priorComplete = std::exchange(complete, true);
            const auto& p = w.Data.Properties;
            const bool  pictured = Pictured(w.Data.Type),
                       panel     = w.Data.Type == UIWidgetType::Panel || w.Data.Type == UIWidgetType::BackgroundBlur;
            auto       id        = !pictured ? AssetID() : w.HasVisualTexture ? w.VisualTexture : w.PictureID;
            const auto shape = pictured && w.VisualState.empty() ? UIShape::Read(p) : w.Shape;
            if (w.Data.Type == UIWidgetType::BackgroundBlur)
            {
                const glm::vec2 scale(ui.Transform[0][0], ui.Transform[1][1]);
                const float     pixels = ui.Instance->PixelScale();
                const float     radius =
                    std::round(std::clamp(UIProperty<int>(w.Data, "BlurRadius", 8), 0, 32) * pixels * scale.x);
                const auto lo = glm::max(glm::vec2(w.Bounds), glm::vec2(w.Clip));
                const auto hi = glm::min(glm::vec2(w.Bounds.z, w.Bounds.w), glm::vec2(w.Clip.z, w.Clip.w));
                if (!ui.Screen)
                {
                    const auto source = ui.Instance->SourceID();
                    if (m_WorldWarnings.insert(source).second && Log::GetCoreLogger())
                        CORE_WARN("UI {} ({}): Background Blur works only on screen.", source.ToString(), w.Path);
                }
                else if (radius > 0 && w.Opacity > 0 && w.Size.x > 0 && w.Size.y > 0 && hi.x > lo.x && hi.y > lo.y &&
                         glm::determinant(w.Transform) != 0)
                {
                    if (m_Stats.Blurs < 4)
                    {
                        g.Blurs.push_back(
                            {g.Batches.size(),
                             glm::inverse(ui.Transform * w.Transform),
                             {glm::vec2(ui.Transform[3]) + lo * scale, glm::vec2(ui.Transform[3]) + hi * scale},
                             shape.Radii(w.Size, pixels),
                             {w.Size, w.Opacity, radius},
                             w.Clip * glm::vec4(scale, scale) +
                                 glm::vec4(glm::vec2(ui.Transform[3]), glm::vec2(ui.Transform[3]))});
                        ++m_Stats.Blurs;
                    }
                    else if (!std::exchange(m_LimitWarned, true) && Log::GetCoreLogger())
                        CORE_WARN("Only four background blurs can be drawn in a view. Extra children still draw.");
                }
            }
            if (pictured && (w.Material().IsValid() || (preview && preview->Shader)) && w.Size.x > 0 && w.Size.y > 0)
            {
                draw = resolve(w);
                if (!draw && GetShaderLibrary())
                    return;
                if (draw)
                    g.Pictures.insert(g.Pictures.end(), draw->Textures.begin(), draw->Textures.end());
            }
            if (panel && !id.IsValid() && !draw)
            {
                auto c = w.Pose && w.Pose->Color ? *w.Pose->Color :
                         w.Styled                ? w.Tint :
                                                   UIVec4(p["BackgroundColor"]) * w.Tint;
                setShape(shape, {}, w.Size);
                if (c.a > 0 || width > 0)
                    quad(w, {0, 0, w.Size.x, w.Size.y}, {0, 0, 1, 1}, c, m_White, m_WhiteSampler, {});
            }
            else if (pictured)
            {
                // Resolve both through the normal cache so switching device needs no upload.
                Ref<Texture2D> pad;
                auto           padID     = w.GamepadTexture;
                auto           padSprite = resolveSprite(padID);
                auto           sprite    = resolveSprite(id);
                if (assets && padID.IsValid())
                {
                    if (preview)
                        preview->Dependencies.insert(padID);
                    pad = picture(padID);
                    if (!pad && ui.Instance->GamepadPrompts())
                        complete &=
                            assets->GetAssetManager().Request<TextureAsset>(padID).State != AssetLoadState::Loading;
                }
                auto image = assets && id.IsValid() ? picture(id) : Ref<Texture2D>();
                if (pad && ui.Instance->GamepadPrompts())
                {
                    image = pad;
                    id     = padID;
                    sprite = padSprite;
                }
                const bool trackTexture = preview && id.IsValid();
                const bool ready =
                    trackTexture && assets && assets->GetAssetManager().Request<TextureAsset>(id).IsReady();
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
                    sampler = m_Samplers.Get(*m_Renderer.GetDevice(), image->GetSampling());
                glm::vec2  texSize = image ? glm::vec2(image->GetWidth(), image->GetHeight()) : glm::vec2(1);
                auto       uv      = sprite ? sprite->UV() : UIVec4(p["UVRect"], {0, 0, 1, 1});
                if (sprite)
                    texSize = glm::vec2(sprite->Picture);
                auto       color   = w.Pose && w.Pose->Color ? *w.Pose->Color :
                                     panel && draw && !p["BackgroundColor"] && w.Styled && !w.VisualMaterial.IsValid() ?
                                                               glm::vec4(1) :
                                     w.Styled ? w.Tint :
                                                UIVec4(p[panel ? "BackgroundColor" : "Color"], glm::vec4(1)) * w.Tint;
                if (!w.Styled && !p["Color"] && !draw && !image &&
                    (w.List || w.Data.Type == UIWidgetType::Dropdown || w.Data.Type == UIWidgetType::Tabs))
                    color = glm::vec4(.1f, .12f, .16f, 1) * w.Tint;
                auto       mode    = UIProperty<std::string>(w.Data, "DrawMode", "Simple");
                if (sprite && !p["DrawMode"] && sprite->Region.Border != glm::vec4(0))
                    mode = "Sliced";
                std::swap(uv.y, uv.w); // Image UVRect is min/max in the engine bottom-left texture convention.
                glm::vec2 origin(0), endPoint = w.Size,
                                     source = texSize * glm::abs(glm::vec2(uv.z - uv.x, uv.w - uv.y));
                if (UIProperty<bool>(w.Data, "PreserveAspect", false) && source.x > 0 && source.y > 0)
                {
                    auto size = source * std::min(w.Size.x / source.x, w.Size.y / source.y);
                    origin    = (w.Size - size) * .5f;
                    endPoint  = origin + size;
                }
                if (w.Data.Type == UIWidgetType::ProgressBar)
                {
                    if (p["FillColor"] || !p["Color"])
                        color = UIVec4(p["FillColor"], glm::vec4(.23f, .51f, .96f, 1));
                    setShape(shape, origin, w.Size);
                    quad(w,
                         {origin, endPoint},
                         uv,
                         UIVec4(p["BackgroundColor"], glm::vec4(.15f, .15f, .15f, 1)),
                         m_White,
                         m_WhiteSampler,
                         uv);
                    const double low  = UIProperty<float>(w.Data, "Min", 0);
                    const double high = UIProperty<float>(w.Data, "Max", 1);
                    float        fraction =
                        high > low ?
                                   float(std::clamp((UIProperty<float>(w.Data, "Value", 0) - low) / (high - low), 0., 1.)) :
                                   0;
                    auto direction = UIProperty<std::string>(w.Data, "Direction", "LeftToRight");
                    int  axis      = direction == "BottomToTop" || direction == "TopToBottom";
                    if (direction == "RightToLeft" || direction == "BottomToTop")
                        origin[axis] += (1 - fraction) * (endPoint[axis] - origin[axis]);
                    else
                        endPoint[axis] = origin[axis] + fraction * (endPoint[axis] - origin[axis]);
                }
                setShape(shape, origin, endPoint - origin);
                if (mode == "Sliced" && UIProperty<bool>(w.Data, "RepeatEdges", false))
                {
                    auto border = sprite ? sprite->Region.Border : UIVec4(p["Borders"]);
                    if (sprite)
                        std::swap(border.y, border.w);
                    const auto  size   = endPoint - origin;
                    const float pixels = ui.Instance->PixelScale();
                    SliceSprite({size, source * pixels, border * pixels, true},
                                uv,
                                false,
                                false,
                                [&](glm::vec4 bounds, glm::vec4 region, glm::vec2 repeat) {
                                    auto box = glm::vec4(origin, origin) + (bounds + .5f) * glm::vec4(size, size);
                                    quad(w,
                                         box,
                                         {0, 0, repeat.x, repeat.y},
                                         color,
                                         texture,
                                         sampler,
                                         region,
                                         {0, 0, 0, 1},
                                         {},
                                         {},
                                         {},
                                         {bounds.x == -.5f, bounds.y == -.5f, bounds.z == .5f, bounds.w == .5f});
                                });
                }
                else if (mode == "Sliced")
                {
                    auto b = glm::max(sprite ? sprite->Region.Border : UIVec4(p["Borders"]), glm::vec4(0));
                    if (sprite)
                        std::swap(b.y, b.w);
                    float sx = b.x + b.z > source.x ? source.x / std::max(.001f, b.x + b.z) : 1,
                          sy = b.y + b.w > source.y ? source.y / std::max(.001f, b.y + b.w) : 1;
                    b *= glm::vec4(sx, sy, sx, sy);
                    auto  border = b * ui.Instance->PixelScale();
                    float fx     = std::min(1.f, (endPoint.x - origin.x) / std::max(.001f, border.x + border.z)),
                          fy     = std::min(1.f, (endPoint.y - origin.y) / std::max(.001f, border.y + border.w));
                    float x[]    = {origin.x, origin.x + border.x * fx, endPoint.x - border.z * fx, endPoint.x},
                          y[]    = {origin.y, origin.y + border.y * fy, endPoint.y - border.w * fy, endPoint.y};
                    if (border.x + border.z >= endPoint.x - origin.x)
                        x[2] = x[1];
                    if (border.y + border.w >= endPoint.y - origin.y)
                        y[2] = y[1];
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
            draw.reset();
            if (w.Data.Type == UIWidgetType::Dropdown)
            {
                const float unit = std::min({ui.Instance->PixelScale(), w.Size.x / 24, w.Size.y / 8});
                const auto  ink  = w.Styled ? w.TextTint : UIVec4(p["TextColor"], glm::vec4(1));
                const float x    = w.Size.x - 14 * unit;
                setShape({}, {}, w.Size);
                for (int j = 0; j < 5; ++j)
                {
                    float y         = w.Size.y * .5f + (j - 2) * unit;
                    float halfWidth = (5 - j) * unit;
                    quad(
                        w, {x - halfWidth, y, x + halfWidth, y + unit}, {0, 0, 1, 1}, ink, m_White, m_WhiteSampler, {});
                }
            }
            width = 0;
            radii = glm::vec4(0);
            if (w.Data.Type == UIWidgetType::Text || w.Data.Type == UIWidgetType::InputField)
            {
                auto style = UITextStyle(w.Data, ui.Instance->PixelScale());
                if (w.RowInk)
                    style.Color = *w.RowInk;
                else if (w.Styled)
                    style.Color = w.TextTint;
                else
                    style.Color *= w.Tint;
                if (w.Pose)
                {
                    const auto& tint = w.Data.Type == UIWidgetType::Text ? w.Pose->Color : w.Pose->TextColor;
                    if (tint)
                        style.Color = *tint;
                }
                const bool composing = w.Composition && w.Composition->Active;
                if (w.Data.Type == UIWidgetType::InputField && (composing || w.Anchor != w.Caret))
                {
                    auto lo = std::min(w.Anchor, w.Caret), hi = std::max(w.Anchor, w.Caret);
                    if (composing)
                        hi = lo + uint32_t(w.Composition->Preedit.size());
                    for (size_t i = 1; i < w.Text.Carets.size(); ++i)
                    {
                        auto a = w.Text.Carets[i - 1], b = w.Text.Carets[i];
                        if (a.Byte < lo || a.Byte >= hi || a.Line != b.Line)
                            continue;
                        auto start = a.Position - w.TextScroll, end = b.Position - w.TextScroll;
                        quad(w,
                             composing ?
                                 glm::vec4(start.x, start.y + 1, end.x, end.y + 2) :
                                 glm::vec4(start.x, start.y - w.Text.SizeUsed, end.x, end.y + w.Text.SizeUsed * .2f),
                             {0, 0, 1, 1},
                             composing ? style.Color : glm::vec4(.2f, .45f, .9f, .45f),
                             m_White,
                             m_WhiteSampler,
                             {});
                    }
                }
                const auto* rich      = w.Text.Rich.get();
                size_t      iconIndex = 0;
                for (size_t index = 0; index <= w.Text.Glyphs.size(); ++index)
                {
                    while (rich && iconIndex < rich->Icons.size() && rich->Icons[iconIndex].BeforeGlyph == index)
                    {
                        const auto&      icon  = rich->Icons[iconIndex++];
                        const YAML::Node icons = p["Icons"];
                        AssetID          id;
                        if (icons && icons[icon.Name])
                            id = AssetID::FromString(icons[icon.Name].Scalar());
                        auto iconSprite = resolveSprite(id);
                        auto image = assets && id.IsValid() ? picture(id) : Ref<Texture2D>();
                        if (id.IsValid() && assets)
                        {
                            auto status = assets->GetAssetManager().Request<TextureAsset>(id);
                            complete &= status.State != AssetLoadState::Loading;
                            if (preview)
                            {
                                preview->Dependencies.insert(id);
                                if (status.IsReady() && assets->IsStreamingTextures())
                                    preview->StreamedTextures[id] = assets->GetStreamedTextureResource(id);
                            }
                        }
                        auto iconUV = iconSprite ? iconSprite->UV() : glm::vec4(0, 0, 1, 1);
                        std::swap(iconUV.y, iconUV.w);
                        auto drawIcon = [&](glm::vec4 box, glm::vec4 region) {
                            quad(w,
                                 box,
                                 region,
                                 image ? glm::vec4(1) : glm::vec4(1, 0, 1, 1),
                                 image ? image->GetResource() : m_White,
                                 image ? m_Samplers.Get(*m_Renderer.GetDevice(), image->GetSampling()) : m_WhiteSampler,
                                 iconUV);
                        };
                        if (iconSprite && iconSprite->Region.Border != glm::vec4(0))
                        {
                            const auto& r      = iconSprite->Region;
                            const auto  size   = glm::vec2(icon.Box.z, icon.Box.w) - glm::vec2(icon.Box);
                            auto        border = r.Border;
                            std::swap(border.y, border.w);
                            const float pixels = ui.Instance->PixelScale();
                            SliceSprite({size, glm::vec2(r.Rect.z, r.Rect.w) * pixels, border * pixels, false},
                                        iconUV,
                                        false,
                                        false,
                                        [&](glm::vec4 b, glm::vec4 region, glm::vec2) {
                                            drawIcon(glm::vec4(glm::vec2(icon.Box), glm::vec2(icon.Box)) +
                                                         (b + .5f) * glm::vec4(size, size),
                                                     region);
                                        });
                        }
                        else
                            drawIcon(icon.Box, iconUV);
                    }
                    if (index == w.Text.Glyphs.size())
                        break;
                    const auto& q = w.Text.Glyphs[index];
                    if (!q.Ready || q.Position.x == q.Position.z || q.Position.y == q.Position.w)
                        continue;
                    auto found = m_Atlases.find(q.Font.get());
                    if (found == m_Atlases.end() || q.Page >= found->second->Pages().size())
                        continue;
                    auto& atlas = *found->second;
                    auto  size  = w.Text.SizeUsed;
                    auto  color = style.Color;
                    bool  bold  = false;
                    if (rich && w.Label && w.Label->Rich)
                    {
                        const auto& span = w.Label->Rich->Spans[rich->GlyphSpans[index]];
                        if (span.Size && style.Size > 0)
                            size *= span.Size * ui.Instance->PixelScale() / style.Size;
                        if (span.Color)
                            color = *span.Color;
                        bold = span.Bold;
                    }
                    auto        shadow   = style.Shadow.Color.a > 0 ?
                                               glm::abs(style.Shadow.Offset) + glm::vec2(style.Shadow.Softness) :
                                               glm::vec2(0);
                    const auto& settings = q.Font->GetData().Settings;
                    const float weight   = bold ? std::min(.008f, .5f * settings.PixelRange / settings.GlyphSize) : 0.f;
                    auto        extra    = (shadow + glm::vec2(style.Outline.Width + weight)) * size;
                    float emUV     = float(q.Font->GetData().Settings.GlyphSize) / GlyphAtlas::PageSize;
                    auto  texExtra = extra / std::max(.001f, size) * emUV;
                    quad(w,
                         q.Position + glm::vec4(-extra, extra) - glm::vec4(w.TextScroll, w.TextScroll),
                         q.UV + glm::vec4(-texExtra.x, texExtra.y, texExtra.x, -texExtra.y),
                         color,
                         atlas.Pages()[q.Page],
                         atlas.Sampler(),
                         {q.UV.x, q.UV.w, q.UV.z, q.UV.y},
                         {float(q.Font->GetData().Settings.PixelRange),
                          float(q.Font->GetData().Settings.GlyphSize),
                          1.f + weight * settings.GlyphSize / settings.PixelRange,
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
            if (cacheable && complete)
                g.Ranges.emplace(w.GeometryToken,
                                 WidgetRange {first, vertices.size() - first, pictures, g.Pictures.size() - pictures});
            complete &= priorComplete;
        });
        if (!extra.empty())
        {
            const auto bytes = extra.size() * sizeof(MaterialVertex);
            g.MaterialVertices =
                m_Renderer.GetDevice()->CreateBuffer({bytes, RH::BufferUsage::Vertex, RH::MemoryUsage::Upload});
            g.MaterialVertices->Write(0, extra.data(), bytes);
        }
        if (!vertices.empty())
        {
            if (ui.LayerColour)
                for (auto& vertex : vertices)
                    vertex.Color = glm::vec4(*ui.LayerColour, vertex.Color.a);
            g.Vertices = m_Renderer.GetDevice()->CreateBuffer(
                {vertices.size() * sizeof(Vertex), RH::BufferUsage::Vertex, RH::MemoryUsage::Upload});
            g.Vertices->Write(0, vertices.data(), vertices.size() * sizeof(Vertex));
        }
        m_Stats.Batches += g.Batches.size();
        g.Quads                       = m_Stats.Quads - start;
        g.Reusable                    = !preview && !ui.LayerColour && complete;
        m_Geometry[ui.Instance.get()] = std::move(g);
        return complete;
    }
    void UIRenderer::AddScreenPasses(RenderGraph&          graph,
                                     const char*           name,
                                     std::vector<GraphUse> uses,
                                     glm::uvec2            size,
                                     const ViewUI*         views,
                                     size_t                count,
                                     Background            background)
    {
        const auto composite = uses.front().Texture;
        auto       append    = [&](const char* label, std::vector<GraphUse> resources, RenderGraph::Record record) {
            const auto pass = graph.AddPass(label, std::move(resources), std::move(record));
            KANS_FRAME_STAT(graph.SetPassDrawCategory(pass, RH::DrawCategory::UI);)
            if (pass)
                graph.OrderAfter(pass, pass - 1);
        };
        size_t startView = 0, startBatch = 0;
        auto   segment = [&](size_t stopView, size_t stopBatch) {
            append(name, stopView == count ? std::move(uses) : uses, [=](RenderGraphContext& c) {
                RH::RenderingDesc target;
                if (background)
                    background(c, target);
                else
                {
                    target.Colors.push_back({c.Texture(composite)});
                    target.Colors.front().Load = RH::LoadOp::Load;
                    c.Commands.BeginRendering(target);
                    c.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
                }
                const auto projection = ScreenProjection(size);
                for (size_t i = startView; i < count && i <= stopView; ++i)
                    if (views[i].Screen)
                        Draw(c.Commands,
                             views[i],
                             projection,
                             target,
                             size,
                             i == startView ? startBatch : 0,
                             i == stopView ? stopBatch : size_t(-1));
                c.Commands.EndRendering();
            });
            background = {};
            startView  = stopView;
            startBatch = stopBatch;
            if (!uses.empty())
                uses.front().Access = GraphAccess::ColorReadWrite;
        };
        GraphTexture snapshot = 0, scratch = 0;
        bool         allocated = false;
        for (size_t i = 0; m_Stats.Blurs && i < count; ++i)
        {
            auto found = m_Geometry.find(views[i].Instance.get());
            if (!views[i].Screen || found == m_Geometry.end())
                continue;
            for (const auto& blur : found->second.Blurs)
            {
                segment(i, blur.Before);
                if (!allocated)
                {
                    RH::TextureDesc desc;
                    desc.Width       = size.x;
                    desc.Height      = size.y;
                    desc.PixelFormat = RH::Format::RGBA8Srgb;
                    desc.Usage       = RH::TextureUsage::Sampled | RH::TextureUsage::CopyDestination;
                    snapshot         = graph.CreateTexture("UI blur snapshot", desc);
                    desc.PixelFormat = RH::Format::RGBA16Float;
                    desc.Usage       = RH::TextureUsage::Sampled | RH::TextureUsage::RenderTarget;
                    scratch          = graph.CreateTexture("UI horizontal blur", desc);
                    allocated        = true;
                }
                append("UI blur copy",
                       {{composite, GraphAccess::TransferRead}, {snapshot, GraphAccess::TransferWrite}},
                       [=](auto& c) { c.Commands.CopyTexture(c.Texture(composite), {}, c.Texture(snapshot)); });
                for (bool vertical : {false, true})
                {
                    const auto            output = vertical ? composite : scratch;
                    std::vector<GraphUse> resources {
                        {snapshot, GraphAccess::SampledRead},
                        {output, vertical ? GraphAccess::ColorReadWrite : GraphAccess::ColorWrite}};
                    const auto game = !vertical && views[i].BlurBackground ?
                                          graph.ImportTexture("Picture behind HUD", views[i].BlurBackground) :
                                          snapshot;
                    if (game != snapshot)
                        resources.push_back({game, GraphAccess::SampledRead});
                    if (vertical)
                        resources.push_back({scratch, GraphAccess::SampledRead});
                    append(vertical ? "UI blur composite" : "UI blur horizontal",
                           std::move(resources),
                           [=](RenderGraphContext& c) {
                               RH::RenderingDesc target;
                               target.Colors.push_back({c.Texture(output)});
                               target.Colors.front().Load = vertical ? RH::LoadOp::Load : RH::LoadOp::Discard;
                               c.Commands.BeginRendering(target);
                               c.Commands.SetViewport({0, 0, float(size.x), float(size.y)});
                               // The vertical taps need a halo of horizontally filtered rows.
                               const glm::vec2 pad(1, vertical ? 1 : 1 + blur.Shape.w);
                               const auto      lo = glm::max(glm::floor(glm::vec2(blur.Bounds) - pad), glm::vec2(0));
                               const auto      hi =
                                   glm::min(glm::ceil(glm::vec2(blur.Bounds.z, blur.Bounds.w) + pad), glm::vec2(size));
                               c.Commands.SetScissor(
                                   {int32_t(lo.x), int32_t(lo.y), uint32_t(hi.x - lo.x), uint32_t(hi.y - lo.y)});
                               if (!m_BlurLayout)
                                   m_BlurLayout =
                                       c.Device.CreateBindGroupLayout({0,
                                                                       {{0, RH::BindingType::UniformBuffer},
                                                                        {1, RH::BindingType::CombinedTextureSampler},
                                                                        {2, RH::BindingType::CombinedTextureSampler}}});
                               RH::PipelineDesc pipeline;
                               pipeline.Program         = Shaders::UIBlur().Program(m_Renderer);
                               pipeline.GroupLayouts    = {m_BlurLayout};
                               pipeline.ColorFormats    = {target.Colors.front().Target->GetDesc().PixelFormat};
                               pipeline.Rasterizer.Cull = RH::CullMode::None;
                               pipeline.Blends.resize(1);
                               c.Commands.BindPipeline(m_Renderer.CachedPipeline(pipeline));
                               struct Uniform
                               {
                                   glm::mat4 Local;
                                   glm::vec4 Radii, Shape, Clip, Direction;
                               } data {blur.Local,
                                       blur.Radii,
                                       blur.Shape,
                                       blur.Clip,
                                       {vertical ? 0.f : 1.f, vertical ? 1.f : 0.f, game != snapshot ? 1.f : 0.f, 0}};
                               auto storage = m_Renderer.AcquireFrameUniforms();
                               c.Commands.Retain(storage);
                               auto range = storage->Allocate(c.Device, sizeof(data));
                               range.Buffer->Write(range.Offset, &data, sizeof(data));
                               c.Commands.BindGroup(c.Device.CreateBindGroup(
                                   {m_BlurLayout,
                                    {{0, range.Buffer, range.Offset, sizeof(data)},
                                     {1, {}, 0, 0, c.Texture(game), m_WhiteSampler},
                                     {2, {}, 0, 0, c.Texture(vertical ? scratch : snapshot), m_WhiteSampler}}}));
                               c.Commands.Draw(3);
                               c.Commands.EndRendering();
                           });
                }
            }
        }
        segment(count, 0);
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
    void
    UIRenderer::ConfigurePipeline(RH::PipelineDesc& p, bool screen, bool doubleSided, bool alwaysOnTop, bool material)
    {
        p.DebugName       = screen ? "Screen UI" : "World UI";
        p.VertexBindings  = {{0, sizeof(Vertex), false}};
        p.Attributes      = {{0, 0, offsetof(Vertex, Position), RH::VertexFormat::Float2},
                             {1, 0, offsetof(Vertex, UV), RH::VertexFormat::Float2},
                             {2, 0, offsetof(Vertex, Color), RH::VertexFormat::Float4},
                             {3, 0, offsetof(Vertex, UVBounds), RH::VertexFormat::Float4},
                             {4, 0, offsetof(Vertex, Metrics), RH::VertexFormat::Float4},
                             {5, 0, offsetof(Vertex, Outline), RH::VertexFormat::Float4},
                             {6, 0, offsetof(Vertex, Shadow), RH::VertexFormat::Float4},
                             {7, 0, offsetof(Vertex, Effects), RH::VertexFormat::Float4}};
        p.Rasterizer.Cull = doubleSided || screen ? RH::CullMode::None : RH::CullMode::Back;
        // Canvas +Y points down; mapping it to a world canvas reverses triangle winding.
        p.Rasterizer.Front = RH::FrontFace::Clockwise;
        p.DepthStencil.DepthTest    = !screen && !alwaysOnTop;
        p.DepthStencil.DepthWrite   = false;
        p.DepthStencil.DepthCompare = RH::CompareOp::LessEqual;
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
        if (material)
        {
            p.VertexBindings.push_back({1, 5 * sizeof(float), false});
            p.Attributes.push_back({8, 1, 0, RH::VertexFormat::Float4});
            p.Attributes.push_back({9, 1, 16, RH::VertexFormat::Float});
        }
    }

    void UIRenderer::Draw(RH::CommandList&         commands,
                          const ViewUI&            ui,
                          const glm::mat4&         projection,
                          const RH::RenderingDesc& target,
                          glm::uvec2               viewport,
                          size_t                   first,
                          size_t                   end)
    {
        auto found = m_Geometry.find(ui.Instance.get());
        if (found == m_Geometry.end() || !found->second.Vertices)
            return;
        auto& g       = found->second;
        auto  device  = m_Renderer.GetDevice();
        auto  storage = m_Renderer.AcquireFrameUniforms();
        commands.Retain(storage);
        if (!m_Layout)
            m_Layout = device->CreateBindGroupLayout(
                {0, {{0, RH::BindingType::UniformBuffer}, {1, RH::BindingType::CombinedTextureSampler}}});
        RH::PipelineDesc p;
        p.Program         = Shaders::UI().Program(m_Renderer);
        p.GroupLayouts    = {m_Layout};
        p.HasDepthStencil = bool(target.Depth.Target);
        if (p.HasDepthStencil)
            p.DepthStencilFormat = target.Depth.Target->GetDesc().PixelFormat;
        for (auto& color : target.Colors)
            p.ColorFormats.push_back(color.Target->GetDesc().PixelFormat);
        p.Samples                      = target.Colors[0].Target->GetDesc().Samples;
        const auto             builtin = p.Program;
        RH::Handle<RH::Shader> bound;
        if (g.MaterialVertices)
            commands.BindVertexBuffers({{0, g.Vertices, 0}, {1, g.MaterialVertices, 0}});
        else
            commands.BindVertexBuffers({{0, g.Vertices, 0}});
        for (size_t index = first; index < end && index < g.Batches.size(); ++index)
        {
            auto& b   = g.Batches[index];
            p.Program = b.Draw ? b.Draw->Program : builtin;
            if (p.Program != bound)
            {
                p.GroupLayouts = {b.Draw ? b.Draw->Engine : m_Layout};
                if (b.Draw)
                    p.GroupLayouts.push_back(b.Draw->Material);
                ConfigurePipeline(p, ui.Screen, ui.DoubleSided, ui.AlwaysOnTop, bool(b.Draw));
                commands.BindPipeline(m_Renderer.CachedPipeline(p));
                bound = p.Program;
            }
            if (b.Draw)
                commands.BindGroup(b.Draw->Group);
            struct Uniform
            {
                glm::mat4 MVP;
                glm::vec4 Clip, Flags;
            } data {projection * ui.Transform, b.Clip, {ui.Screen ? 1.f : 0.f, m_Time, 0, 0}};
            auto range = storage->Allocate(*device, sizeof(data));
            range.Buffer->Write(range.Offset, &data, sizeof(data));
            commands.BindGroup(device->CreateBindGroup(
                {p.GroupLayouts.front(),
                 {{0, range.Buffer, range.Offset, sizeof(data), {}, {}}, {1, {}, 0, 0, b.Texture, b.Sampler}}}));
            glm::vec2 min(0), max(viewport);
            if (ui.Screen)
            {
                const glm::vec2 scale(ui.Transform[0][0], ui.Transform[1][1]);
                min = glm::clamp(glm::floor(glm::vec2(ui.Transform[3]) + glm::vec2(b.Clip) * scale), min, max);
                max =
                    glm::clamp(glm::ceil(glm::vec2(ui.Transform[3]) + glm::vec2(b.Clip.z, b.Clip.w) * scale), min, max);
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
            {
                if (std::find(out.begin(), out.end(), b.Texture) == out.end())
                    out.push_back(b.Texture);
                if (b.Draw)
                    for (const auto& image : b.Draw->Images)
                        if (image && std::find(out.begin(), out.end(), image) == out.end())
                            out.push_back(image);
            }
        return out;
    }

#ifndef KANS_COOKED_PLAYER
    const Shaders::Family Shaders::UI {1, [](unsigned) -> Shaders::Source {
                                           return {"UI", ShaderText::UIVertex, ShaderText::UIFragment};
                                       }};

    const Shaders::Family Shaders::UIBlur {1, [](unsigned) -> Shaders::Source {
                                               return {"UI blur", BlurVertex, BlurFragment};
                                           }};
#endif

} // namespace Kans
