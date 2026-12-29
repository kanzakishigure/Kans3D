#include <imgui.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Scene/Components.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/UI/UIComponents.h"
#include "ComponentEditors.h"
#include "UI/EditorIcons.h"
#include "UI/PropertyGrid.h"

namespace Kans::ComponentEditors
{
    void DrawUIScreen(Entity entity, ComponentUI& ui)
    {
        static const UIScreenComponent defaults;
        auto                           c       = entity.GetComponent<UIScreenComponent>();
        bool                           changed = false;
        if (PropertyGrid::BeginGroup("Screen UI"))
        {
            changed |= ui.AssetPicker("UI", AssetType::UI, c.UI);
            changed |= PropertyGrid::Checkbox("Visible", c.Visible, &defaults.Visible);
            changed |= PropertyGrid::Checkbox("Safe area", c.UseSafeArea, &defaults.UseSafeArea);
            changed |= PropertyGrid::Int("Sort order", c.SortOrder, -1000, 1000, &defaults.SortOrder);
            const char* modes[] {"Overlay", "Screen", "Modal"};
            int         mode        = int(c.Mode);
            const int   defaultMode = int(defaults.Mode);
            if (PropertyGrid::Combo("Mode", modes, 3, mode, &defaultMode))
            {
                c.Mode  = UIScreenMode(mode);
                changed = true;
            }
            if (PropertyGrid::Row("Initial focus", nullptr, !c.InitialFocus.empty()))
            {
                auto scene    = ui.GetScene();
                auto instance = scene ? scene->GetRenderWorld().GetUIInstance(entity) : nullptr;
                bool missing  = !c.InitialFocus.empty() && instance && !instance->Find(c.InitialFocus);
                auto label    = c.InitialFocus.empty() ? std::string("Automatic") : c.InitialFocus;
                if (missing)
                    label += " (missing)";
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##initialFocus", label.c_str()))
                {
                    if (ImGui::Selectable("Automatic", c.InitialFocus.empty()))
                    {
                        c.InitialFocus.clear();
                        changed = true;
                    }
                    auto list = [&](auto&& self, const auto& nodes) -> void {
                        for (auto& w : nodes)
                        {
                            if (w.Interactable && ImGui::Selectable(w.Path.c_str(), w.Path == c.InitialFocus))
                            {
                                c.InitialFocus = w.Path;
                                changed        = true;
                            }
                            self(self, w.Children);
                        }
                    };
                    if (instance)
                        list(list, instance->Widgets());
                    ImGui::EndCombo();
                }
            }
            changed |= PropertyGrid::Checkbox("Close on back", c.CloseOnBack, &defaults.CloseOnBack);
            PropertyGrid::EndGroup();
        }
        if (changed)
            entity.SetComponent<UIScreenComponent>(c);
    }

    void DrawUIWorld(Entity entity, ComponentUI& ui)
    {
        static const UIWorldComponent defaults;
        auto                          c       = entity.GetComponent<UIWorldComponent>();
        bool                          changed = false;
        if (PropertyGrid::BeginGroup("World UI"))
        {
            changed |= ui.AssetPicker("UI", AssetType::UI, c.UI);
            changed |= PropertyGrid::Checkbox("Visible", c.Visible, &defaults.Visible);
            changed |= PropertyGrid::Int("Sort order", c.SortOrder, -1000, 1000, &defaults.SortOrder);
            // The canvas's reference resolution is stretched over this size in metres.
            if (PropertyGrid::Row("Size", nullptr, c.WorldSize != defaults.WorldSize))
            {
                ImGui::SetNextItemWidth(c.WorldSize != defaults.WorldSize ?
                                            ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4 :
                                            -FLT_MIN);
                changed |= ImGui::DragFloat2("##size", &c.WorldSize.x, 0.01f, 0.01f, 1000.0f, "%.2f m");
                if (PropertyGrid::RowReset(c.WorldSize != defaults.WorldSize))
                    c.WorldSize = defaults.WorldSize, changed = true;
            }
            PropertyGrid::EndGroup();
        }
        if (PropertyGrid::BeginGroup("Rendering", nullptr, nullptr, c.Billboard != defaults.Billboard || c.AlwaysOnTop))
        {
            const char* modes[] {"None", "Face camera", "Upright"};
            int         mode        = int(c.Billboard);
            const int   defaultMode = int(defaults.Billboard);
            if (PropertyGrid::Combo("Billboard", modes, 3, mode, &defaultMode))
                c.Billboard = TextBillboard(mode), changed = true;
            changed |= PropertyGrid::Checkbox("Always on top", c.AlwaysOnTop, &defaults.AlwaysOnTop);
            changed |= PropertyGrid::Checkbox("Double sided", c.DoubleSided, &defaults.DoubleSided);
            PropertyGrid::EndGroup();
        }
        if (changed)
            entity.SetComponent<UIWorldComponent>(c);
    }

    void DrawSpriteAnimator(Entity entity, ComponentUI& ui)
    {
        auto c = entity.GetComponent<SpriteAnimatorComponent>();
        if (PropertyGrid::BeginGroup("Sprite Animator"))
        {
            bool changed = ui.AssetPicker("Asset", AssetType::SpriteAnimation, c.Asset);
            changed |= PropertyGrid::InputText("Animation", c.Start);
            if (PropertyGrid::Row("Speed"))
                changed |= ImGui::DragFloat("##speed", &c.Speed, .01f);
            changed |= PropertyGrid::Checkbox("Random frame", c.RandomStart);
            changed |= PropertyGrid::Checkbox("Unscaled time", c.Unscaled);
            changed |= PropertyGrid::Checkbox("Play on start", c.PlayOnStart);
            changed |= PropertyGrid::Checkbox("Manual", c.Manual);
            PropertyGrid::EndGroup();
            if (changed)
            {
                c.Player.reset();
                entity.SetComponent<SpriteAnimatorComponent>(c);
            }
        }
    }
    void DrawSprite(Entity entity, ComponentUI& ui)
    {
        static const SpriteRendererComponent defaults;
        auto                                 c       = entity.GetComponent<SpriteRendererComponent>();
        bool                                 changed = false;
        if (PropertyGrid::BeginGroup("Sprite"))
        {
            changed |= ui.AssetPicker("Material", AssetType::Material, c.Material);
            if (c.Material.IsValid())
            {
                if (auto* assets = ui.GetAssets())
                {
                    const auto material = assets->Request<MaterialDataAsset>(c.Material);
                    if (material.IsReady())
                    {
                        const auto& data   = material.Asset->GetData();
                        const auto  shader = assets->Request<ShaderDataAsset>(
                            IsStandardShader(data.Shader) ? StandardShaderID() : data.Shader);
                        if (shader.IsReady())
                            if (const char* error = SpriteMaterialError(data.Render.AlphaMode, shader.Asset->GetData()))
                                ImGui::TextWrapped("%s", error);
                    }
                }
            }
            changed |= ui.AssetPicker("Sprite", AssetType::Sprite, c.Sprite);
            changed |= PropertyGrid::Checkbox("Custom depth", c.RenderCustomDepth);
            int stencil = c.CustomStencil;
            if (c.RenderCustomDepth && PropertyGrid::Int("Custom stencil", stencil, 0, 255))
            {
                c.CustomStencil = uint8_t(std::clamp(stencil, 0, 255));
                changed         = true;
            }
            const char* snaps[] = {"Project", "On", "Off"};
            int         snap    = c.PixelSnap ? (*c.PixelSnap ? 1 : 2) : 0;
            if (PropertyGrid::Combo("Snap to pixels", snaps, 3, snap))
            {
                c.PixelSnap = snap ? std::optional<bool>(snap == 1) : std::nullopt;
                changed     = true;
            }
            if (auto* scene = ui.GetScene();
                scene && c.PixelSnap.value_or(scene->GetPicture().SnapSprites) && c.Sprite.IsValid() && ui.GetAssets())
            {
                auto sprite = ui.GetAssets()->Request<SpriteAsset>(c.Sprite);
                auto camera = scene->GetCameraEntity();
                if (camera && sprite.IsReady())
                {
                    const auto& settings = camera.GetComponent<CameraComponent>();
                    auto        picture  = LayoutPicture(scene->GetPicture(), scene->GetViewportSize());
                    CameraPass  pass {camera.GetUUID(), {}, settings, scene->GetWorldTransform(camera)};
                    const auto  rect       = pass.Pixels(picture.Size);
                    const auto  eye        = pass.CameraFor({rect.z, rect.w});
                    const auto  model      = eye.viewMatrix * scene->GetWorldTransform(entity);
                    const auto  projection = eye.camera.GetProjectionMatrix();
                    auto        axes       = model;
                    for (int i = 0; i < 2; ++i)
                    {
                        axes[i].x *= projection[0][0] * rect.z * .5f;
                        axes[i].y *= projection[1][1] * rect.w * .5f;
                        axes[i].z = 0;
                    }
                    const float fit = glm::length(glm::vec2(axes[1]));
                    if (!UniformSpritePixels(axes))
                        ImGui::TextDisabled("Use equal projected scale on both axes for exact pixels.");
                    else if (projection[2][3] == 0.f)
                    {
                        if (std::abs(fit - sprite.Asset->PixelsPerUnit) > .01f)
                            ImGui::TextDisabled("For exact pixels, use %.2f pixels per unit.", fit);
                    }
                    else if (std::abs(model[0].z) + std::abs(model[1].z) > .0001f)
                        ImGui::TextDisabled("Face the camera for exact pixels.");
                    else if (sprite.Asset->PixelsPerUnit > 0 &&
                             std::abs(fit + model[3].z * sprite.Asset->PixelsPerUnit) > .01f)
                        ImGui::TextDisabled("For exact pixels, place at %.2f units.",
                                            fit / sprite.Asset->PixelsPerUnit);
                }
            }
            if (c.Sprite.IsValid())
            {
                int mode = int(c.DrawMode);
                if (PropertyGrid::Row("Draw mode") && ImGui::Combo("##mode", &mode, "Simple\0Sliced\0Tiled\0"))
                {
                    c.DrawMode = SpriteDrawMode(mode);
                    changed    = true;
                }
                if (c.DrawMode == SpriteDrawMode::Sliced && PropertyGrid::Row("Repeat"))
                    changed |= ImGui::Checkbox("##repeat", &c.Repeat);
                if (c.DrawMode != SpriteDrawMode::Simple)
                {
                    if (PropertyGrid::Row("Size") && ImGui::DragFloat2("##size", &c.Size.x, .01f))
                    {
                        c.Size  = glm::max(c.Size, glm::vec2(0));
                        changed = true;
                    }
                }
                else if (PropertyGrid::Row("Size") && ImGui::Button("Reset size"))
                    entity.PatchComponent<TransformComponent>(
                        [](auto& transform) { transform.Scale.x = transform.Scale.y = 1; });
            }
            else
                changed |= ui.AssetPicker("Texture", AssetType::Texture, c.Texture);
            changed |= PropertyGrid::Color4("Color", c.Color, &defaults.Color);
            if (PropertyGrid::Row("Flip"))
            {
                changed |= ImGui::Checkbox("X", &c.FlipX);
                ImGui::SameLine();
                changed |= ImGui::Checkbox("Y", &c.FlipY);
            }
            if (c.Material.IsValid())
            {
                // The short values below leave room for full labels in a narrow inspector.
                PropertyGrid::BeginFree();
                const float width = ImGui::CalcTextSize("Receive shadows").x + ImGui::GetStyle().ItemSpacing.x + 4;
                PropertyGrid::Begin("##spriteFlags", width / EditorTheme::Scale());
                auto& facing = c.Facing;
                int   cast   = !c.CastShadows ? 0 : facing.ShadowOnly ? 3 : facing.BothSides ? 2 : 1;
                if (PropertyGrid::Row("Cast shadows", nullptr, cast != 1) &&
                    ImGui::Combo("##cast", &cast, "Off\0On\0Both sides\0Shadow only\0"))
                {
                    c.CastShadows     = cast != 0;
                    facing.BothSides  = cast == 2;
                    facing.ShadowOnly = cast == 3;
                    changed           = true;
                }
                if (c.CastShadows && PropertyGrid::Row("Face light",
                                                       "Turn each shadow toward its light around the sprite's vertical "
                                                       "axis. Ray tracing uses the visible pose."))
                    changed |= ImGui::Checkbox("##faceLight", &facing.ShadowFacesLight);
                int billboard = int(facing.Billboard);
                if (PropertyGrid::Row("Billboard") &&
                    ImGui::Combo("##billboard", &billboard, "Off\0Camera\0Vertical\0"))
                {
                    facing.Billboard = SpriteBillboard(billboard);
                    changed          = true;
                }
                int normal = facing.FixedNormal;
                if (PropertyGrid::Row("Normal") && ImGui::Combo("##normal", &normal, "Surface\0Fixed\0"))
                {
                    facing.FixedNormal = normal != 0;
                    changed            = true;
                }
                if (facing.FixedNormal && PropertyGrid::Row("Direction"))
                    changed |= ImGui::DragFloat3("##direction", &facing.Normal.x, .01f);
                if (PropertyGrid::Row("Receive shadows", nullptr, !c.ReceiveShadows))
                    changed |= ImGui::Checkbox("##receive", &c.ReceiveShadows);
            }
            if (!c.Material.IsValid())
                changed |= PropertyGrid::Int("Sorting order", c.SortingOrder, -1000, 1000, &defaults.SortingOrder);
            if (c.Material.IsValid())
            {
                PropertyGrid::End();
                PropertyGrid::EndFree();
            }
            PropertyGrid::EndGroup();
        }
        // The part of the texture shown (atlas cells) and how often it repeats.
        if (!c.Sprite.IsValid() &&
            PropertyGrid::BeginGroup("Region", nullptr, nullptr, c.UVRect != defaults.UVRect || c.TilingFactor != 1))
        {
            const bool modified = c.UVRect != defaults.UVRect;
            if (PropertyGrid::Row("UV rect", "Min U, min V, max U, max V", modified))
            {
                ImGui::SetNextItemWidth(modified ? ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4 :
                                                   -FLT_MIN);
                changed |= ImGui::DragFloat4("##uv", &c.UVRect.x, 0.001f, 0.0f, 1.0f, "%.3f");
                if (PropertyGrid::RowReset(modified))
                    c.UVRect = defaults.UVRect, changed = true;
            }
            const float tiling = 1;
            changed |= PropertyGrid::Float("Tiling", c.TilingFactor, 0.01f, 0.0f, 100.0f, "%.2f", &tiling);
            PropertyGrid::EndGroup();
        }
        if (changed)
            entity.SetComponent<SpriteRendererComponent>(c);
    }
} // namespace Kans::ComponentEditors
