#include "kspch.h"
#include "RenderView.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include <algorithm>
#include <cmath>
#include "Kans3D/Renderer/Lighting/ShadowMaps.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans
{
    void RenderView::ApplyScalability()
    {
        struct Preset
        {
            uint32_t     Directional, Local, SpotAtlas;
            ShadowFilter Filter;
            float        FogPixelScale;
            uint32_t     FogSlices, AOSlices, AOSteps, ReflectionSteps, BloomLevels;
            bool         FullScreenSpace, HalfEffects;
        };
        // High preserves scene-authored quality and the viewport-dependent bloom chain.
        if (Quality == ScalabilityTier::High)
            return;
        MeshLodBias += Quality == ScalabilityTier::Low ? 1.f : Quality == ScalabilityTier::Medium ? .5f : -.5f;
        constexpr Preset low {512, 256, 1024, ShadowFilter::PCF3x3, 2.f, 32, 1, 3, 32, 4, false, true};
        constexpr Preset medium {1024, 512, 2048, ShadowFilter::PCF5x5Tent, 1.5f, 48, 2, 4, 64, 5, false, true};
        constexpr Preset epic {4096, 2048, 4096, ShadowFilter::PCSS, .75f, 96, 4, 8, 192, 10, true, false};
        const auto& preset = Quality == ScalabilityTier::Low ? low : Quality == ScalabilityTier::Medium ? medium : epic;
        const auto  shadows = [&](ShadowSettings& settings, uint32_t resolution) {
            settings.Resolution = resolution;
            settings.Filter     = preset.Filter;
        };
        shadows(Scene.dirLight.Shadows, preset.Directional);
        shadows(Scene.pointLight.Shadows, preset.Local);
        for (auto& light : Scene.pointLights)
            shadows(light.Shadows, preset.Local);
        for (auto& light : Scene.spotLights)
            shadows(light.Shadows, preset.Local);
        SpotShadowAtlasSize                               = preset.SpotAtlas;
        auto& pixels = Environment.Fog.GridPixelSize;
        pixels = uint32_t(std::clamp(std::round(float(pixels) * preset.FogPixelScale), 2.f, 64.f));
        Environment.Fog.DepthSlices                       = preset.FogSlices;
        Environment.AmbientOcclusion.FullResolution       = preset.FullScreenSpace;
        Environment.AmbientOcclusion.Slices               = preset.AOSlices;
        Environment.AmbientOcclusion.Steps                = preset.AOSteps;
        Environment.Reflections.HalfResolution = Environment.ScreenSpaceReflections.HalfResolution = !preset.FullScreenSpace;
        Environment.ScreenSpaceReflections.MaxSteps       = preset.ReflectionSteps;
        BloomMipLimit                                     = preset.BloomLevels;
        HalfResolutionEffects = BeamHalfResolution = preset.HalfEffects;
    }

    void
    ExtractMeshDraws(RenderView& view, const ViewMeshSubmission& submission, SceneViewMode mode, const GpuMesh* mesh)
    {
        if (!mesh)
            return;
        const auto& component = submission.Mesh;
        for (size_t i = 0; i < mesh->Sections.size(); ++i)
        {
            if (component.Section && *component.Section != i)
                continue;
            const auto& section  = mesh->Sections[i];
            const auto  slot     = section.MaterialSlot;
            const auto  material = slot < component.Materials.size() && component.Materials[slot].IsValid() ?
                                       component.Materials[slot] :
                                       mesh->MaterialSlots[slot].DefaultMaterial;
            view.Draws.push_back({component.Mesh,
                                  submission.Transform,
                                  material,
                                  mode,
                                  submission.Stencil,
                                  section.LocalBounds,
                                  {},
                                  false,
                                  uint32_t(i),
                                  submission.EntityID,
                                  submission.InstanceRoot,
                                  {},
                                  false,
                                  component.CastShadows,
                                  component.ReceiveShadows,
                                  {},
                                  {},
                                  component.RenderCustomDepth,
                                  component.CustomStencil});
            view.Draws.back().CullScreenSize = component.CullScreenSize;
        }
    }
    Frustum::Frustum(const glm::mat4& matrix)
    {
        const auto rows = glm::transpose(matrix);
        m_Planes        = {
            rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1], rows[2], rows[3] - rows[2]};
    }
    bool Frustum::IntersectsSpot(const SpotLight& light) const
    {
        // Visible fog is inside the camera frustum. Test the apex and the support of the end disc.
        const float range = light.Range > 0 ? light.Range : light.Shadows.Validated().MaxDistance;
        const float length = light.Beam.Enabled ? std::max(range, light.Beam.Length) : range;
        const float radius = length * std::tan(glm::radians(std::clamp(light.OuterConeAngle, .01f, 89.f)));
        const auto axis = glm::length(light.Direction) > 1e-6f ? glm::normalize(light.Direction) : glm::vec3(0, 0, -1);
        for (auto plane : m_Planes)
        {
            const glm::vec3 normal(plane);
            const float apex = glm::dot(normal, light.Position) + plane.w;
            if (apex >= -1e-4f)
                continue;
            const float axial = glm::dot(normal, axis);
            if (apex + axial * length + radius * glm::length(normal - axis * axial) < -1e-4f)
                return false;
        }
        return true;
    }
    bool Frustum::Intersects(const Bounds& bounds) const
    {
        if (!bounds.IsValid())
            return true; // Unavailable bounds must never hide geometry.
        for (const auto& plane : m_Planes)
        {
            const float x        = plane.x >= 0 ? bounds.Max.x : bounds.Min.x;
            const float y        = plane.y >= 0 ? bounds.Max.y : bounds.Min.y;
            const float z        = plane.z >= 0 ? bounds.Max.z : bounds.Min.z;
            const float distance = ((plane.x * x + plane.y * y) + plane.z * z) + plane.w;
            const float tolerance =
                1e-5f * (std::abs(plane.x * x) + std::abs(plane.y * y) + std::abs(plane.z * z) + std::abs(plane.w) + 1);
            if (std::isfinite(distance) && distance < -tolerance)
                return false;
        }
        return true;
    }
    void ExtractDrawLists(RenderView& view, const Frustum* frustum)
    {
        view.Culling                = {};
        view.MaterialOrder.clear();
        view.Opaque.clear();
        view.Mask.clear();
        view.Blend.clear();
        std::vector<ViewReadyDraw> transparent;
        view.MaterialOrder.reserve(view.Draws.size());
        {
            KANS_PROFILE_SCOPE("Visibility and draw list build");
            for (size_t i = 0; i < view.Draws.size(); ++i)
            {
                const auto& draw = view.Draws[i];
                view.Culling.SectionProxies += draw.SectionCount;
                if (!draw.GpuCull)
                {
                    KANS_FRAME_STAT(++view.Culling.BoundsTested;)
                    if (frustum &&
                        !frustum->Intersects(draw.HasWorldBounds ? draw.WorldBounds :
                                                                   draw.LocalBounds.Transformed(draw.Transform)))
                        continue;
                    view.Culling.InFrustum += draw.SectionCount;
                    KANS_FRAME_STAT(++view.Culling.BoundsVisible;)
                }
                if (!draw.Ready || (draw.Sprite && draw.Sprite->Facing.ShadowOnly))
                    continue;
                if (IsTransparentMaterial(draw.Render.AlphaMode))
                {
                    const auto center = glm::vec3(draw.Transform * glm::vec4(draw.LocalBounds.Center(), 1));
                    const auto point  = draw.Sprite && view.Sorting.Active() &&
                                               !view.Sorting.Get({draw.EntityID, draw.Sprite->Part}).Centre ?
                                            glm::vec3(draw.Sprite->EntityTransform[3]) :
                                        draw.Sprite && view.Sorting.Active() ? draw.Sprite->DisplayCentre :
                                                                               center;
                    const auto offset = point - view.Scene.sceneCamera.Position;
                    transparent.push_back({i, draw.Render, view.Sorting.Distance(offset)});
                }
                else
                    view.MaterialOrder.push_back({i, draw.Render, 0});
            }
            for (size_t i = 0; i < view.Texts.size(); ++i)
            {
                const auto& text = view.Texts[i];
                if (frustum && !frustum->Intersects(text.WorldBounds))
                    continue;
                if (text.Style.Text.empty() || !view.Highlights.Isolate.empty())
                    continue;
                const auto transform = TextWorldTransform(
                    text.Style, text.Transform, view.Scene.sceneCamera.Position, view.Scene.sceneCamera.viewMatrix);
                const auto local = text.Layout->LocalBounds();
                const auto center =
                    local.IsValid() ? glm::vec3(transform * glm::vec4(local.Center(), 1)) : glm::vec3(transform[3]);
                const auto          offset = center - view.Scene.sceneCamera.Position;
                MaterialRenderState render;
                render.AlphaMode = MaterialAlphaMode::Blend;
                transparent.push_back({i, render, view.Sorting.Distance(offset), true, text.Style.AlwaysOnTop});
            }
            for (size_t i = 0; i < view.UIs.size(); ++i)
            {
                const auto& ui = view.UIs[i];
                if (ui.Screen || (frustum && !frustum->Intersects(ui.WorldBounds)))
                    continue;
                auto                offset = ui.WorldBounds.Center() - view.Scene.sceneCamera.Position;
                MaterialRenderState render;
                render.AlphaMode = MaterialAlphaMode::Blend;
                transparent.push_back({i, render, view.Sorting.Distance(offset), false, ui.AlwaysOnTop, true});
            }
        }
        KANS_PROFILE_SCOPE("Sort scene draw lists");
        if (!view.Sorting.Active())
            std::stable_sort(transparent.begin(), transparent.end(), [](const auto& a, const auto& b) {
                if (a.AlwaysOnTop != b.AlwaysOnTop)
                    return !a.AlwaysOnTop;
                return a.DistanceSquared > b.DistanceSquared;
            });
        else
        {
            // Resolve the common case (siblings or disjoint outer groups) once per
            // submission instead of looking up both owners on every comparison.
            struct Entry
            {
                SortingKey        Key;
                const SortingKey* Root;
                size_t            Index;
            };
            std::vector<Entry> entries;
            entries.reserve(transparent.size());
            for (size_t i = 0; i < transparent.size(); ++i)
            {
                const auto  subject = view.SortingOwner(transparent[i]);
                const auto& data    = view.Sorting.Get(subject);
                const auto& path    = view.Sorting.Path(data.Group);
                entries.push_back({{data.Layer, data.Order, transparent[i].DistanceSquared, subject.ID},
                                   path.empty() ? nullptr : &path.front(),
                                   i});
            }
            std::stable_sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
                if (a.Root == b.Root)
                    return a.Key < b.Key;
                if (!a.Root || !b.Root || a.Root->ID != b.Root->ID)
                    return (a.Root ? *a.Root : a.Key) < (b.Root ? *b.Root : b.Key);
                return view.Sorting.Before(view.SortingOwner(transparent[a.Index]),
                                           a.Key.Distance,
                                           view.SortingOwner(transparent[b.Index]),
                                           b.Key.Distance);
            });
            // Preserve mesh slots, sorting only the depth-writing sprite slots. Depth still resolves separate planes.
            std::vector<ViewReadyDraw> sprites;
            for (const auto& item : view.MaterialOrder)
                if (view.Draws[item.DrawIndex].Sprite)
                    sprites.push_back(item);
            std::stable_sort(sprites.begin(), sprites.end(), [&](const auto& a, const auto& b) {
                const auto distance = [&](const ViewReadyDraw& item) {
                    const auto& draw  = view.Draws[item.DrawIndex];
                    auto        point = view.Sorting.Get({draw.EntityID, draw.Sprite->Part}).Centre ?
                                            draw.Sprite->DisplayCentre :
                                            glm::vec3(draw.Sprite->EntityTransform[3]);
                    return view.Sorting.Distance(point - view.Scene.sceneCamera.Position);
                };
                return view.Sorting.Before(view.SortingOwner(a), distance(a), view.SortingOwner(b), distance(b));
            });
            auto next = sprites.begin();
            for (auto& item : view.MaterialOrder)
                if (view.Draws[item.DrawIndex].Sprite)
                    item = *next++;
            for (const auto& entry : entries)
                view.MaterialOrder.push_back(transparent[entry.Index]);
        }
        if (!view.Sorting.Active())
            view.MaterialOrder.insert(view.MaterialOrder.end(), transparent.begin(), transparent.end());
        for (const auto& draw : view.MaterialOrder)
        {
            if (draw.Text || draw.UI)
                continue;
            auto& list = IsTransparentMaterial(draw.Render.AlphaMode)     ? view.Blend :
                         draw.Render.AlphaMode == MaterialAlphaMode::Mask ? view.Mask :
                                                                            view.Opaque;
            list.push_back(draw.DrawIndex);
        }
    }
    EngineFrameUniforms MakeLightingUniforms(const SceneInfo& scene)
    {
        EngineFrameUniforms frame;
        frame.CameraPosition = glm::vec4(scene.sceneCamera.Position, 1);
        const size_t count   = scene.pointLights.empty() ?
                                   (LightRadiance(scene.pointLight) != glm::vec3(0) ? 1 : 0) :
                                   std::min(scene.pointLights.size(), size_t(EnginePointUniformLimit));
        for (size_t i = 0; i < count; ++i)
        {
            const auto& light       = scene.pointLights.empty() ? scene.pointLight : scene.pointLights[i];
            auto        radiance                   = LightRadiance(light, ToCandela(light.Intensity, light.Unit));
            frame.PointPositions[i] = glm::vec4(light.Position, 1);
            frame.PointRadiance[i]                 = glm::vec4(radiance, 0);
            frame.PointSpecular[i]                 = glm::vec4(glm::vec3(light.SpecularScale), 0);
            const auto contact                     = light.ContactShadows.Validated();
            frame.PointRadiance[i].w               = contact.Enabled ? contact.Length : 0;
            frame.PointSpecular[i].w               = contact.Enabled ? contact.Thickness : 0;
            frame.PointDiffuseScales[i / 4][i % 4] = light.DiffuseScale;
            frame.PointRanges[i / 4][i % 4]        = std::max(0.0f, light.Range);
            if (i < EngineLightCount)
            {
                frame.LightPositions[i] = glm::vec4(light.Position, 1);
                frame.LightColors[i]    = glm::vec4(radiance * light.DiffuseScale, 0);
                frame.LightDiffuse[i]   = frame.LightColors[i];
            }
        }
        const auto& light           = scene.dirLight;
        const float directionLength = glm::length(light.Dirction);
        if ((scene.HasDirectionalLight || LightRadiance(light) != glm::vec3(0)) && directionLength > 1e-6f)
        {
            frame.DirectionalDirection = glm::vec4(light.Dirction / directionLength, 1);
            frame.DirectionalRadiance  = glm::vec4(LightRadiance(light), 0);
            frame.DirectionalSpecular  = glm::vec4(glm::vec3(light.SpecularScale), 0);
            const auto contact          = light.ContactShadows.Validated();
            frame.DirectionalRadiance.w = contact.Enabled ? contact.Length : 0;
            frame.DirectionalSpecular.w = contact.Enabled ? contact.Thickness : 0;
            frame.DirectionalScales.x  = light.DiffuseScale;
        }
        size_t spots = std::min(scene.spotLights.size(), size_t(EngineSpotLightLimit));
        for (size_t i = 0; i < spots; ++i)
        {
            const auto& spot           = scene.spotLights[i];
            float       outer          = std::clamp(spot.OuterConeAngle, .01f, 89.0f),
                        inner          = std::clamp(spot.InnerConeAngle, 0.0f, outer);
            frame.SpotPositionRange[i] = glm::vec4(spot.Position, std::max(0.0f, spot.Range));
            auto direction = glm::length(spot.Direction) > 1e-6f ? glm::normalize(spot.Direction) : glm::vec3(0, 0, -1);
            frame.SpotDirectionOuter[i] = glm::vec4(direction, std::cos(glm::radians(outer)));
            frame.SpotRadianceInner[i] =
                glm::vec4(LightRadiance(spot, ToCandela(spot.Intensity, spot.Unit, SpotSolidAngle(inner, outer))),
                          std::cos(glm::radians(inner)));
            frame.SpotScales[i] = glm::vec4(spot.DiffuseScale, spot.SpecularScale, 0, 0);
            const auto contact           = spot.ContactShadows.Validated();
            frame.SpotScales[i].z        = contact.Enabled ? contact.Length : 0;
            frame.SpotScales[i].w        = contact.Enabled ? contact.Thickness : 0;
            frame.SpotViewProjection[i]  = SpotViewProjection(spot);
            float angle                  = glm::radians(std::isfinite(spot.CookieRotation) ? spot.CookieRotation : 0.f);
            auto  scale                  = glm::max(spot.CookieScale, glm::vec2(.001f));
            frame.SpotCookieTransform[i] = {std::cos(angle) / scale.x,
                                            std::sin(angle) / scale.x,
                                            -std::sin(angle) / scale.y,
                                            std::cos(angle) / scale.y};
        }
        const size_t areas = std::min(scene.areaLights.size(), size_t(EngineAreaLightLimit));
        for (size_t i = 0; i < areas; ++i)
        {
            const auto& a = scene.areaLights[i];
            const float width =
                a.Shape == AreaLightShape::Disc ? 2 * std::max(.001f, a.Radius) : std::max(.001f, a.Width);
            const float height         = a.Shape == AreaLightShape::Disc ? width : std::max(.001f, a.Height);
            frame.AreaPositionRange[i] = glm::vec4(a.Position, std::max(0.f, a.Range));
            frame.AreaRightWidth[i]    = glm::vec4(a.Right, width);
            frame.AreaUpHeight[i]      = glm::vec4(a.Up, height);
            const float area = a.Shape == AreaLightShape::Disc ? LightPi * width * width * .25f : width * height;
            frame.AreaRadiance[i] =
                glm::vec4(LightRadiance(a, AreaLightRadiance(a.Intensity, a.Unit, area, a.TwoSided)),
                          a.Shape == AreaLightShape::Disc ? 1 : 0);
            frame.AreaScales[i] = {a.DiffuseScale,
                                   a.SpecularScale,
                                   a.TwoSided ? 1 : 0,
                                   a.SourceTexture.IsValid() || a.SourceTextureHandle ? 1 : 0};
        }
        frame.LightingInfo = {float(count),
                              scene.sceneCamera.camera.ResolvePostProcess(scene.PostProcess).Exposure,
                              float(spots),
                              float(areas)};
        return frame;
    }
} // namespace Kans

namespace Kans
{
    void ApplyProjectSpotShadows(RenderView& view)
    {
        const auto& settings = KansFileSystem::GetProjectMeshLodSettings();
        view.MaxShadowedSpotLights = uint32_t(std::clamp(settings.MaxShadowedSpotLights, 0, 32));
        view.HalfRateSpotShadows = settings.HalfRateSpotShadows;
    }

    glm::uvec4 CameraPass::Pixels(glm::uvec2 size) const
    {
        const auto rect = Settings.Rectangle;
        if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.z) || !std::isfinite(rect.w))
            return {};
        auto pixel = [&](glm::vec2 uv) { return glm::uvec2(glm::round(glm::clamp(uv, 0.f, 1.f) * glm::vec2(size))); };
        auto start = pixel(glm::vec2(rect));
        auto end   = pixel(glm::vec2(rect) + glm::vec2(rect.z, rect.w));
        return {start, glm::max(start, end) - start};
    }

    RenderCamera CameraPass::CameraFor(glm::uvec2 size) const
    {
        auto camera = Settings.SceneCamera;
        if (!Settings.FixedAspectRatio && size.x && size.y)
            camera.SetViewportSize(size.x, size.y);
        return {camera, glm::inverse(Transform), glm::vec3(Transform[3]), EntityID};
    }

    std::optional<RenderView> MakeRuntimeView(Scene& scene, glm::uvec2 viewport)
    {
        const auto entity = scene.GetCameraEntity();
        if (!entity)
            return std::nullopt;
        const auto transform = scene.GetWorldTransform(entity);
        RenderView view;
        ApplyProjectSpotShadows(view);
        view.GameCameras                    = true;
        view.Picture                        = scene.GetPicture();
        view.ConstrainPicture               = entity.GetComponent<CameraComponent>().FixedAspectRatio;
        view.Scene.PostProcess            = scene.GetPostProcessSettings();
        view.Fade                           = scene.TimelineFade();
        view.FrameTimeDelta               = scene.GetFrameTimeDelta();
        view.Viewport                     = viewport;
        view.Scene.sceneCamera.camera     = entity.GetComponent<CameraComponent>().SceneCamera;
        view.Scene.sceneCamera.SourceEntity = entity.GetUUID();
        view.Scene.sceneCamera.Position   = glm::vec3(transform[3]);
        view.Scene.sceneCamera.viewMatrix = glm::inverse(transform);
        return view;
    }
} // namespace Kans
