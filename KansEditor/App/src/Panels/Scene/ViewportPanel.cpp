#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/Renderer/View/RenderLayers.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "ViewportPanel.h"
#include "Panels/Tiles/TilePalette.h"
#include <imgui_internal.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/type_ptr.hpp>
#include "Kans3D/Animation/AnimatorComponent.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Input/Input.h"
#include "Kans3D/Core/Math/Math.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/RHI/Backend.h"
#include "Kans3D/Renderer/Lighting/DynamicGI.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Scene/Components/Components.h"
#include "../../Debug/CaptureControls.h"
#include "Components/ComponentEditors.h"
#include "Panels/ContentBrowser/FileDropTargets.h"
#include "KansEditorCore/Audio/AudioEditing.h"
#include "KansEditorCore/Viewport/DropPlacement.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Gizmo/ViewCube.h"
#include "LightHelpers.h"
#include "UI/Docking/PanelFocus.h"
#include "UI/Widgets/BloomSettingsWidget.h"
#include "UI/Widgets/EditorIcons.h"
#include "UI/Fields/MaterialSlotRow.h"
#include "UI/Windows/ModalInput.h"
#include "UI/Windows/PlayWindow.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/Widgets.h"
#include "VolumeShell.h"

namespace Kans
{
    namespace
    {
        // The camera button's views, in EditorCamera::View order (their names are saved per scene).
        constexpr const char* ViewNames[] = {"Perspective", "Top", "Bottom", "Front", "Back", "Right", "Left"};
    } // namespace

    using Widgets::OverlayGroup;
    using Widgets::ToolButton;

    void ViewportPanel::SetContext(Ref<Scene> scene, ViewportClient* client)
    {
        if (m_Scene != scene)
        {
            m_Rect.End(true);
            m_RectSelection.clear();
            m_IsolatedLayer.reset();
            m_Press2D.reset();
            m_LastHits.clear();
            m_MenuHits.clear();
            m_GizmoTargets.Restore();
            m_GizmoTargets.Clear();
            m_Gizmo.Reset();
            m_Modal.Reset();
            m_ModalTarget = ModalTarget::None;
            m_ModalThisFrame = false;
        }
        m_Scene  = std::move(scene);
        m_Client = client;
        m_Size   = {0, 0}; // Re-applies the viewport size to the new scene.
        if (m_Scene && m_PendingSceneOptions)
        {
            const auto options = *m_PendingSceneOptions;
            ApplyViewOptions(options);
        }
    }

    ViewportOptions ViewportPanel::GetViewOptions() const
    {
        ViewportOptions o;
        o.AmbientOcclusionBuffer = m_AmbientOcclusionDebug;
        o.BentNormalsBuffer = m_BentNormalsDebug;
        o.ReflectionDebug        = m_ReflectionDebug;
        o.ViewMode               = m_ViewMode;
        o.ShowIcons              = m_ShowIcons;
        o.ShowProbes             = m_ShowProbes;
        o.ShowVolumes             = m_ShowVolumes;
        o.ShowVolumeSamples             = m_ShowVolumeSamples;
        o.ShowCameraProbes             = m_ShowCameraProbes;
        o.ShowTake                      = m_ShowTake;
        o.ShowStats              = m_ShowStats;
        o.GizmoSize              = m_GizmoSize;
        o.RPicksScaleTool        = m_RPicksScaleTool;
        if (m_Scene)
        {
            const auto& state = m_Scene->GetRenderWorld().Settings.Piplinestate;
            o.Grid            = state.EnableGridShader;
            o.Outline         = state.EnableOutline;
            o.Stencil         = state.EnableStencil;
            o.DebugNormals    = state.EnableDebugNormal;
        }
        else if (m_PendingSceneOptions)
        {
            o.Grid         = m_PendingSceneOptions->Grid;
            o.Outline      = m_PendingSceneOptions->Outline;
            o.Stencil      = m_PendingSceneOptions->Stencil;
            o.DebugNormals = m_PendingSceneOptions->DebugNormals;
        }
        o.PhysicsView        = uint32_t(m_PhysicsView);
        o.ShowAllAudio       = m_ShowAllAudio;
        o.ShowOcclusionRays  = m_ShowOcclusionRays;
        o.EditorCameraInPlay = m_UseEditorCameraInPlay;
        o.GameView           = m_GameView;
        o.Tool               = uint8_t(m_Tool);
        o.Orientation        = m_Orientation;
        o.Pivot              = m_PivotMode;
        o.SnapPlane          = m_SnapPlane;
        o.Snap               = m_GizmoSnap;
        o.SnapMove           = m_SnapMove;
        o.SnapRotate         = m_SnapRotate;
        o.SnapScale          = m_SnapScale;
        return o;
    }

    void ViewportPanel::ApplyViewOptions(const ViewportOptions& o)
    {
        m_AmbientOcclusionDebug = o.AmbientOcclusionBuffer;
        m_BentNormalsDebug = o.BentNormalsBuffer;
        m_ReflectionDebug       = std::clamp(o.ReflectionDebug, 0, 3);
        m_ViewMode              = o.ViewMode;
        m_ShowIcons             = o.ShowIcons;
        m_ShowProbes            = o.ShowProbes;
        m_ShowVolumes            = o.ShowVolumes;
        m_ShowVolumeSamples            = o.ShowVolumeSamples;
        m_ShowCameraProbes            = o.ShowCameraProbes;
        m_ShowTake                     = o.ShowTake;
        m_ShowStats             = o.ShowStats;
        m_GizmoSize             = o.GizmoSize;
        m_RPicksScaleTool       = o.RPicksScaleTool;
        if (m_Scene)
        {
            auto& state             = m_Scene->GetRenderWorld().Settings.Piplinestate;
            state.EnableGridShader  = o.Grid;
            state.EnableOutline     = o.Outline;
            state.EnableStencil     = o.Stencil;
            state.EnableDebugNormal = o.DebugNormals;
            m_PendingSceneOptions.reset();
        }
        else
            m_PendingSceneOptions = o;
        m_PhysicsView           = PhysicsDebugFlags(o.PhysicsView);
        m_ShowAllAudio          = o.ShowAllAudio;
        m_ShowOcclusionRays     = o.ShowOcclusionRays;
        m_UseEditorCameraInPlay = o.EditorCameraInPlay;
        m_GameView              = o.GameView;
        m_Tool                  = Tool((std::min)(o.Tool, uint8_t(Tool::Rectangle)));
        m_Orientation           = o.Orientation;
        m_PivotMode             = o.Pivot;
        m_SnapPlane             = o.SnapPlane;
        m_GizmoSnap             = o.Snap;
        m_SnapMove              = o.SnapMove;
        m_SnapRotate            = o.SnapRotate;
        m_SnapScale             = o.SnapScale;
    }

    glm::vec2 ViewportPanel::ImagePixel(ImVec2 point) const
    {
        return (glm::vec2(point.x, point.y) - m_Image.Position) * glm::vec2(m_Size) / m_Image.Size;
    }

    void ViewportPanel::Set2D(bool enabled)
    {
        if (enabled == Is2D() || IsGizmoDragging())
            return;
        m_ViewCube = {};
        m_Press2D.reset();
        m_LastHits.clear();
        if (enabled)
        {
            m_ReturnCamera = m_Camera;
            m_ReturnView   = m_ViewName;
            const bool xz  = KansFileSystem::Sorting().PlaneXZ;
            m_Camera.SetPlane(xz);
            m_ViewName = xz ? "Top" : "Front";
        }
        else
        {
            m_Camera = *m_ReturnCamera;
            m_Camera.SetViewportSize(m_Size.x, m_Size.y);
            m_ViewName = m_ReturnView;
            m_ReturnCamera.reset();
            if (m_Tool == Tool::Rectangle)
                m_Tool = Tool::Move;
        }
        m_Refresh.Valid = false;
    }

    EditorViewCamera ViewportPanel::GetCameraState() const
    {
        EditorViewCamera state {m_Camera.GetState(), m_ViewName};
        if (m_ReturnCamera)
        {
            state.ReturnCamera = m_ReturnCamera->GetState();
            state.ReturnView   = m_ReturnView;
            state.UnlitSprites = m_UnlitSprites;
        }
        return state;
    }

    void ViewportPanel::SetCameraState(const EditorViewCamera& camera)
    {
        if (!m_Camera.SetState(camera.Camera))
            return;
        m_ViewCube = {};
        m_ReturnCamera.reset();
        m_UnlitSprites = camera.UnlitSprites;
        if (camera.ReturnCamera)
        {
            m_ReturnCamera = m_Camera;
            if (!m_ReturnCamera->SetState(*camera.ReturnCamera))
                m_ReturnCamera.reset();
            m_ReturnView = ViewNames[0];
            for (const char* name : ViewNames)
                if (camera.ReturnView == name)
                    m_ReturnView = name;
            if (m_ReturnCamera)
                m_Camera.SetPlane(KansFileSystem::Sorting().PlaneXZ);
        }
        if (!Is2D() && m_Tool == Tool::Rectangle)
            m_Tool = Tool::Move;
        m_ViewName = ViewNames[0];
        for (const char* name : ViewNames)
            if (camera.View == name)
                m_ViewName = name;
    }

    void ViewportPanel::Draw()
    {
        m_Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        m_Hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows);
        if (!m_Scene || !m_Client)
        {
            ImGui::TextDisabled("No scene.");
            return;
        }
        const ImVec2 size = ImGui::GetContentRegionAvail();
        m_Min             = ImGui::GetCursorScreenPos();
        m_Max             = {m_Min.x + size.x, m_Min.y + size.y};
        // Resize and render in this frame, so the image always matches the panel. Through a scene
        // camera that constrains its aspect ratio the image keeps that ratio, with black bars.
        float aspect = 0.0f;
        if (UsesSceneCamera())
            if (auto& camera = m_Scene->GetCameraEntity().GetComponent<CameraComponent>(); camera.FixedAspectRatio)
                aspect = GameImageAspect(m_Scene->GetPicture().Mode, camera.SceneCamera.GetAspectRatio());
        m_Image = FitViewportImage({m_Min.x, m_Min.y}, {size.x, size.y}, aspect);
        Resize({m_Image.Size.x, m_Image.Size.y});
        if (Is2D() && !CaptureControls::CameraID)
        {
            const bool xz = KansFileSystem::Sorting().PlaneXZ;
            if (m_Camera.Forward() != (xz ? glm::vec3(0, -1, 0) : glm::vec3(0, 0, -1)) || !m_Camera.IsOrthographic())
                m_Camera.SetPlane(xz);
            m_ViewName = xz ? "Top" : "Front";
        }
        // Outline the selection with its descendants' meshes; the renderer resolves
        // them after this frame's asset updates.
        Entity selected = m_Hierarchy.GetSelected();
        // Element editing draws its own selection instead of the entity outline.
        bool           editing = m_MeshTool.IsEditing(selected) && !UsesSceneCamera();
        ViewHighlights highlights;
        // Game View shows the scene as the game would: no selection outline.
        if (selected && !UsesSceneCamera() && !editing && !m_GameView)
        {
            highlights.Selected.push_back(selected.GetUUID());
            for (auto entity : m_Hierarchy.GetSelection())
                if (entity != selected)
                    highlights.Selected.push_back(entity.GetUUID());
        }
        if (m_HighlightSource && !UsesSceneCamera() && !editing && !m_GameView)
            m_HighlightSource(highlights);
        if (m_DropSlot)
            highlights.Highlights.push_back({m_DropSlot->first, m_DropSlot->second, Widgets::SlotHoverColor});
        m_Client->SetHighlights(std::move(highlights));
        if (CaptureControls::HideOverlays)
            m_Client->SetGizmo({});
        if (!m_PlayVisible)
            m_Refresh.Valid = false;
        if (!m_PlayVisible || m_Refresh.Update(true, m_Hovered, m_Size, ViewProjection(), GetViewOptions(), m_Grid))
            Render();
        if (selected && m_Client->HiddenInEditor().count(selected.GetUUID()))
        {
            selected = {};
            editing  = false;
        }

        m_ImageHovered = DrawGameImage(static_cast<ImTextureID>(m_Client->GetOutput()),
                                       m_Image,
                                       m_Min,
                                       m_Max,
                                       m_Client->ShowingCameraPicture());
        if (const auto& error = m_Client->GetRenderError(); !error.Message().empty())
        {
            const auto&  theme   = EditorTheme::Colors();
            auto*        draw    = ImGui::GetWindowDrawList();
            const float  padding = EditorTheme::Px(4);
            const float  height  = ImGui::GetTextLineHeight() + padding * 2;
            const ImVec2 end {m_Max.x, std::min(m_Max.y, m_Min.y + height)};
            draw->AddRectFilled(m_Min, end, ImGui::GetColorU32(theme.Danger));
            draw->PushClipRect(m_Min, end, true);
            draw->AddText(
                {m_Min.x + padding, m_Min.y + padding}, ImGui::GetColorU32(theme.Text), error.Message().c_str());
            draw->PopClipRect();
            if (ImGui::IsMouseHoveringRect(m_Min, end))
                ImGui::SetTooltip(
                    "%s\nFailed frames: %llu", error.Message().c_str(), static_cast<unsigned long long>(error.Count()));
        }
        if (m_Playing)
        {
            // A colored frame marks play mode; changes made now are discarded on stop.
            ImGui::GetWindowDrawList()->AddRect(m_Min, m_Max, IM_COL32(60, 170, 255, 255), 0.0f, 0, 3.0f);
        }
        if (!CaptureControls::HideOverlays && m_ShowTake && !m_TakeTime.empty())
            OverlayGroup({m_Max.x - EditorTheme::Px(124), m_Max.y - EditorTheme::Px(42)},
                         [&] { ImGui::TextColored({1, .24f, .24f, 1}, ICON_FA_CIRCLE "  %s", m_TakeTime.c_str()); });
        if (UsesSceneCamera() && m_Client && m_Scene && !CaptureControls::HideOverlays && !m_Client->SoloCamera)
        {
            const auto layout = LayoutPicture(m_Scene->GetPicture(), m_Client->GetSize());
            OverlayGroup({m_Min.x + EditorTheme::Px(8), m_Max.y - EditorTheme::Px(36)},
                         [&] { ImGui::Text("%u x %u   %.3g x", layout.Size.x, layout.Size.y, layout.Scale().x); });
        }
        if (m_GameInput && UsesSceneCamera())
        {
            m_GameWindow = ImGui::GetCurrentWindow();
            if (!CaptureControls::HideOverlays)
            {
                DrawToolbar();
                const auto mouse = ImGui::GetIO().MousePos;
                const bool toolbar = mouse.y >= m_Min.y + EditorTheme::Px(8) &&
                    mouse.y <= m_Min.y + EditorTheme::Px(44) &&
                    (mouse.x <= m_ToolbarLayout.LeftEnd || mouse.x >= m_ToolbarLayout.RightStart);
                m_ImageHovered &= !toolbar && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive();
            }
            m_GameClick = FocusGameImage(m_ImageHovered);
            if (m_GameInput->Owned || m_GameClick)
            {
                if (m_Navigation == Navigation::Look)
                    Input::SetCursorMode(CursorMode::Normal);
                m_Navigation = Navigation::None;
                m_Client->SetGizmo({});
                if (!CaptureControls::HideOverlays)
                    DrawStatsOverlay();
                return;
            }
        }
        if (CaptureControls::HideOverlays) return;
        AcceptDrop();
        DrawSceneOverlays();
        m_ModalThisFrame = m_Modal.IsActive();
        BeginHandles();
        DrawPhysicsOverlay();
        DrawAudioOverlay();
        if (!Is2D() && !m_Playing && !editing && selected && !UsesSceneCamera() && m_Scene->GetAssetManager() &&
            !m_Client->HiddenInEditor().count(selected.GetUUID()) && selected.HasComponent<SpriteRendererComponent>())
        {
            const auto& sprite = selected.GetComponent<SpriteRendererComponent>();
            if (sprite.DrawMode != SpriteDrawMode::Simple && sprite.Sprite.IsValid())
            {
                auto status = m_Scene->GetAssetManager()->Request<SpriteAsset>(sprite.Sprite);
                if (status.IsReady())
                {
                    const auto world = sprite.PictureTransform(m_Scene->GetWorldTransform(selected));
                    auto       pivot = status.Asset->Region.Pivot;
                    if (sprite.FlipX)
                        pivot.x = 1 - pivot.x;
                    if (sprite.FlipY)
                        pivot.y = 1 - pivot.y;
                    auto                size = sprite.Size;
                    Gizmo::HandleResult result;
                    for (int axis = 0; axis < 2; ++axis)
                    {
                        const auto  distance = pivot[axis] > .5f ? -pivot[axis] : 1 - pivot[axis];
                        const float length   = glm::length(glm::vec3(world[axis])) * std::abs(distance);
                        if (length == 0)
                            continue;
                        Gizmo::LinearHandle h;
                        h.Direction = glm::vec3(world[axis]) * (distance / length);
                        h.Origin    = glm::vec3(world[3]) +
                                   glm::vec3(world[1 - axis]) * ((.5f - pivot[1 - axis]) * size[1 - axis]);
                        h.Min       = 0;
                        float value = length * size[axis];
                        auto  drag  = m_Handles.Linear(
                            Gizmo::MakeHandleId(uint64_t(selected.GetUUID()), 0x53505200ull + axis), h, value);
                        if (drag.Changed)
                            size[axis] = value / length;
                        result |= drag;
                    }
                    if (result.Started)
                        m_Handles.Stash(sprite.Size);
                    if (result.Cancelled)
                        if (const auto* start = m_Handles.Stashed<glm::vec2>())
                            size = *start;
                    if (result.Changed)
                        selected.PatchComponent<SpriteRendererComponent>([&](auto& c) { c.Size = size; });
                }
            }
        }
        if (!m_Playing && !editing && selected && !UsesSceneCamera() && selected.HasComponent<LineComponent>() &&
            !m_Client->HiddenInEditor().count(selected.GetUUID()))
        {
            auto       line    = selected.GetComponent<LineComponent>();
            const auto world   = line.WorldSpace ? glm::mat4(1) : m_Scene->GetWorldTransform(selected);
            bool       changed = false;
            if (std::abs(glm::determinant(world)) > 1e-10f)
                for (size_t i = 0; i < line.Points.size(); ++i)
                {
                    auto id   = Gizmo::MakeHandleId(uint64_t(selected.GetUUID()), 0x4c494e4500000000ull + i);
                    auto p    = glm::vec3(world * glm::vec4(line.Points[i], 1));
                    auto drag = m_Handles.Point(id, {}, p);
                    if (drag.Started)
                        m_Handles.Stash(line.Points[i]);
                    if (drag.Changed)
                    {
                        line.Points[i] = glm::vec3(glm::inverse(world) * glm::vec4(p, 1));
                        changed        = true;
                    }
                    if (drag.Cancelled)
                        if (auto start = m_Handles.Stashed<glm::vec3>())
                        {
                            line.Points[i] = *start;
                            changed        = true;
                        }
                    if (m_Handles.Hot() == id && ImGui::GetIO().KeyShift &&
                        ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                    {
                        if (ImGui::GetIO().KeyCtrl)
                            line.Points.erase(line.Points.begin() + i);
                        else
                        {
                            auto next =
                                i + 1 < line.Points.size() ? line.Points[i + 1] : line.Points[i] + glm::vec3(1, 0, 0);
                            line.Points.insert(line.Points.begin() + i + 1, (line.Points[i] + next) * .5f);
                        }
                        m_SwallowRightClick = true;
                        changed             = true;
                        break;
                    }
                }
            if (changed)
                selected.SetComponent(line);
        }
        // A particle entity's VFX handles edit (or show) its system asset, outside play.
        if (!m_Playing && !editing)
            VfxHandles(selected);
        // Cloth painting takes the left button over the cloth (selection and the gizmo wait).
        if (m_ClothPaint.IsActive() && !m_Client->HiddenInEditor().count(m_ClothPaint.GetEntity()) &&
            !UsesSceneCamera() && !m_Playing)
        {
            const ClothPaintTool::View view {m_Min, m_Max, &m_Camera, m_Scene.get()};
            m_ClothPaint.DrawOverlay(view);
            m_ClothPaint.Update(view, m_ImageHovered && !ImGui::IsAnyItemHovered());
        }
        if (editing)
        {
            m_MeshTool.DrawOverlay(selected, EditView());
            if (m_MeshTool.Update(selected, EditView()) == MeshEditTool::Release::Missed)
            {
                // A click on no element may pick another entity; empty space keeps this one.
                Entity hit = EntityAt(ImGui::GetIO().MousePos);
                if (hit && hit != selected)
                    m_Hierarchy.SetSelected(hit);
            }
        }
        if (!m_GameWindow)
            DrawToolbar();
        DrawViewCube();
        // After the toolbar and the view cube, so the gizmo knows whether they have the pointer.
        if (ComponentEditors::AnchorPickScene == m_Scene.get() && m_Scene)
        {
            if (!selected || selected.GetUUID() != ComponentEditors::AnchorPickOwner ||
                !selected.HasComponent<SurfaceAnchorComponent>() || m_Playing || UsesSceneCamera() ||
                ImGui::IsKeyPressed(ImGuiKey_Escape))
                ComponentEditors::AnchorPickScene = nullptr;
            else
            {
                if (m_ImageHovered && !ImGui::IsAnyItemHovered())
                {
                    auto mouse               = ImGui::GetIO().MousePos;
                    auto [origin, direction] = m_Camera.ScreenRay({mouse.x - m_Min.x, mouse.y - m_Min.y});
                    bool click               = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
                    if (ComponentEditors::PreviewAnchor(*m_Scene,
                                                        selected,
                                                        origin,
                                                        direction,
                                                        click,
                                                        [&](glm::vec3 a, glm::vec3 b, ImU32 color, float width) {
                                                            OverlaySegment(
                                                                ImGui::GetWindowDrawList(), a, b, color, width);
                                                        }) &&
                        click)
                        ComponentEditors::AnchorPickScene = nullptr;
                }
                return;
            }
        }
        DrawGizmo();
        DrawStatsOverlay();
        // After the overlays, so clicks on their widgets do not navigate.
        HandleNavigation();
        HandleShortcuts();
    }

    UIViewport ViewportPanel::GameViewport() const
    {
        auto view = GameImageViewport(m_Image, m_Size);
        if (m_GameWindow && m_GameWindow->Viewport)
            view.Window = m_GameWindow->Viewport->PlatformHandle;
        return view;
    }

    bool ViewportPanel::GameFocused() const
    {
        const auto* focused = ImGui::GetCurrentContext()->NavWindow;
        if (!m_GameWindow || !focused || focused->RootWindow != m_GameWindow->RootWindow)
            return false;
        auto* viewport = m_GameWindow->Viewport;
        auto  focus    = ImGui::GetPlatformIO().Platform_GetWindowFocus;
        return viewport && (!focus || (viewport->PlatformWindowCreated && focus(viewport)));
    }

    void ViewportPanel::DrawInputHint(bool recent) const
    {
        if (!m_GameWindow || CaptureControls::HideOverlays || (m_GameInput->Owned && !recent))
            return;
        const char* hint = m_GameInput->Owned ? "Shift+F1: release the mouse and keyboard" : "Click to control the game";
        const ImVec2 size = ImGui::CalcTextSize(hint);
        const float pad = EditorTheme::Px(6);
        const ImVec2 pos {m_Image.Position.x + (m_Image.Size.x - size.x) * .5f,
                          m_Image.Position.y + m_Image.Size.y - size.y - pad * 3};
        auto* draw = m_GameWindow->DrawList;
        draw->PushClipRect(m_GameWindow->InnerRect.Min, m_GameWindow->InnerRect.Max);
        draw->AddRectFilled({pos.x - pad, pos.y - pad}, {pos.x + size.x + pad, pos.y + size.y + pad},
                            IM_COL32(18, 18, 22, 225), EditorTheme::Px(4));
        draw->AddText(pos, ImGui::GetColorU32(EditorTheme::Colors().Text), hint);
        draw->PopClipRect();
    }

    void ViewportPanel::GameInput(UIInputState& input) const
    {
        const auto released = input.ButtonUp;
        const auto pointer = input.Pointer;
        GameImageInput(m_ImageHovered, input);
        if (m_GameInput && !m_ImageHovered)
            input.Pointer = pointer;
        for (size_t i = 0; i < released.size(); ++i)
            input.ButtonUp[i] |= released[i];
    }

    void ViewportPanel::Resize(ImVec2 size)
    {
        const glm::uvec2 pixels = CaptureControls::Width ? glm::uvec2(CaptureControls::Width, CaptureControls::Height) :
            glm::uvec2(std::max(1.0f, size.x), std::max(1.0f, size.y));
        if (pixels == m_Size)
            return;
        m_Size = pixels;
        m_Client->Resize(pixels);
        m_Camera.SetViewportSize(pixels.x, pixels.y);
        // A New Editor Window sizes the scene's cameras itself while it plays.
        if (!(m_Playing && m_GameInOwnWindow))
            m_Scene->OnViewportResize(pixels.x, pixels.y);
    }

    bool ViewportPanel::UsesSceneCamera() const
    {
        // Without a primary camera, play mode still shows the editor view. Play in a window of its
        // own leaves this one on the editor camera; a timeline preview can look through the camera
        // its cuts make primary.
        ViewportCameraState state;
        state.Playing            = m_Playing;
        state.EditorCameraInPlay = m_UseEditorCameraInPlay;
        state.GameInOwnWindow    = m_GameInOwnWindow;
        state.GameView           = m_GameView;
        state.PreviewSceneCamera = m_PreviewSceneCamera;
        state.SceneHasCamera     = m_Scene && m_Scene->GetCameraEntity();
        return Kans::ShowsSceneCamera(state);
    }

    glm::mat4 ViewportPanel::ViewProjection() const
    {
        if (!UsesSceneCamera())
            return m_Camera.GetViewProjection();
        Entity camera = m_Scene->GetCameraEntity();
        return camera.GetComponent<CameraComponent>().SceneCamera.GetProjectionMatrix() *
               glm::inverse(m_Scene->GetWorldTransform(camera));
    }

    void ViewportPanel::Render()
    {
        // The game camera shows what the game renders: no editor grid or outlines.
        if (CaptureControls::CameraID)
        {
            auto entity = m_Scene->GetEntityByUUID(CaptureControls::CameraID);
            if (entity && entity.HasComponent<CameraComponent>())
            {
                auto lens = entity.GetComponent<CameraComponent>().SceneCamera;
                if (!entity.GetComponent<CameraComponent>().FixedAspectRatio)
                    lens.SetViewportSize(m_Size.x, m_Size.y);
                static_cast<Camera&>(m_Camera) = lens;
                m_Camera.SetViewMatrix(glm::inverse(m_Scene->GetWorldTransform(entity)));
            }
        }
        m_Client->SetViewMode(m_ViewMode);
        m_Client->SetReflectionDebug(m_ReflectionDebug);
        m_Client->SetAmbientOcclusionDebug(m_AmbientOcclusionDebug);
        m_Client->SetBentNormalsDebug(m_BentNormalsDebug);
        // Game View hides the grid (its look is an editor preference).
        GridSettings grid = m_Grid;
        grid.Enabled      = !m_GameView;
        m_Client->Planar  = Is2D() && !UsesSceneCamera() && !CaptureControls::CameraID;
        if (m_Client->Planar)
        {
            grid.FixedCells = true;
            grid.CellSize   = m_SnapPlane.Cell(m_SnapMove, KansFileSystem::Sorting().PixelsPerUnit);
        }
        m_Client->IsolatedLayer = m_IsolatedLayer;
        m_Client->UnlitSprites  = m_Client->Planar && m_UnlitSprites;
        m_Client->SetGrid(grid);
        if (!UsesSceneCamera() || !m_Client->RenderGame())
            m_Client->RenderEditor(m_Camera);
    }

    MeshEditTool::View ViewportPanel::EditView() { return {m_Min, m_Max, &m_Camera, m_Scene.get()}; }

    std::vector<UUID> ViewportPanel::PickStack(glm::vec2 pixel)
    {
        std::vector<UUID> result;
        if (!m_Client || !m_Size.x || !m_Size.y ||
            !(pixel.x >= 0 && pixel.y >= 0 && pixel.x < m_Size.x && pixel.y < m_Size.y))
            return result;
        const auto screen = m_Image.Position + pixel * m_Image.Size / glm::vec2(m_Size);
        for (const auto& [center, id] : m_Icons)
            if (glm::distance(screen, glm::vec2(center.x, center.y)) < EditorTheme::Px(14))
                result.push_back(id);
        std::vector<ScenePickHit> stack;
        m_Client->Pick(ViewProjection(), {uint32_t(pixel.x), m_Size.y - 1 - uint32_t(pixel.y)}, false, &stack);
        for (const auto& hit : stack)
            if (std::find(result.begin(), result.end(), hit.EntityID) == result.end())
                result.push_back(hit.EntityID);
        return result;
    }

    void ViewportPanel::Select2D(bool over)
    {
        const auto& io = ImGui::GetIO();
        glm::vec2   mouse(io.MousePos.x, io.MousePos.y);
        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            // A background press otherwise starts an ImGui window move. Its repeated
            // focus requests dismiss the list while the button is still held.
            ImGui::SetWindowFocus();
            ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ImGui::GetID("##PlanePress"));
            m_Press2D      = mouse;
            m_ControlPress = m_RectOwnsPointer || m_Gizmo.IsDragging();
        }
        if (m_ControlPress && io.MouseDragMaxDistanceSqr[0] > 0)
            m_Press2D.reset();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            m_Press2D.reset();
        if (m_Press2D)
        {
            auto start  = *m_Press2D;
            auto select = [&](UUID id) {
                auto entity = m_Scene->GetEntityByUUID(id);
                if (io.KeyCtrl)
                    m_Hierarchy.ToggleSelected(entity);
                else
                    m_Hierarchy.SetSelected(entity);
            };
            if (glm::distance(start, mouse) > EditorTheme::Px(4))
            {
                auto       draw = ImGui::GetWindowDrawList();
                const auto low = glm::min(start, mouse), high = glm::max(start, mouse);
                draw->AddRectFilled({low.x, low.y}, {high.x, high.y}, IM_COL32(80, 170, 245, 40));
                draw->AddRect({low.x, low.y}, {high.x, high.y}, IM_COL32(80, 170, 245, 230));
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
                {
                    const auto plane = Plane();
                    auto       view  = GizmoView();
                    auto       a = plane.Project(view.RayAt(start).Origin), b = plane.Project(view.RayAt(mouse).Origin);
                    if (!io.KeyCtrl)
                        m_Hierarchy.SetSelected({});
                    for (auto e : Gizmo::PlanarObjects(*m_Scene, m_Client->HiddenInEditor()))
                        if (Gizmo::ObjectFrame(*m_Scene, e, plane).Touches(a, b, m_SnapPlane.Enclose))
                            m_Hierarchy.ToggleSelected(e);
                    m_LastHits.clear();
                }
            }
            else if ((io.KeyAlt && !m_Rect.Active()) || io.MouseDownDuration[0] > .45f || ImGui::IsMouseReleased(0))
            {
                auto hits = PickStack(ImagePixel({start.x, start.y}));
                if (io.KeyAlt || io.MouseDownDuration[0] > .45f)
                {
                    if (m_ControlPress)
                    {
                        m_Rect.End(true);
                        m_Gizmo.Reset();
                        m_GizmoTargets.Clear();
                    }
                    m_MenuHits = std::move(hits);
                    if (!m_MenuHits.empty())
                        ImGui::OpenPopup("Under pointer");
                }
                else
                {
                    m_Cycle =
                        !hits.empty() && hits == m_LastHits && glm::distance(m_LastPoint, start) <= EditorTheme::Px(3) ?
                            (m_Cycle + 1) % hits.size() :
                            0;
                    m_LastPoint = start;
                    m_LastHits  = std::move(hits);
                    if (!m_ControlPress || !m_LastHits.empty())
                        select(m_LastHits.empty() ? UUID(0) : m_LastHits[m_Cycle]);
                }
                m_Press2D.reset();
            }
            if (!ImGui::IsMouseDown(0))
                m_Press2D.reset();
        }
        if (ImGui::BeginPopup("Under pointer"))
        {
            for (UUID id : m_MenuHits)
                if (auto e = m_Scene->GetEntityByUUID(id))
                {
                    ImGui::PushID(std::to_string(uint64_t(id)).c_str());
                    if (ImGui::MenuItem(e.GetComponent<TagComponent>().Tag.c_str()))
                        m_Hierarchy.SetSelected(e);
                    ImGui::PopID();
                }
            ImGui::EndPopup();
        }
    }

    void ViewportPanel::PickAt(ImVec2 mouse)
    {
        Entity hit = EntityAt(mouse);
        // Ctrl adds to the selection or removes from it; a Ctrl-click on nothing keeps it.
        if (ImGui::GetIO().KeyCtrl)
            m_Hierarchy.ToggleSelected(hit);
        else
            m_Hierarchy.SetSelected(hit);
    }

    Entity ViewportPanel::EntityAt(ImVec2 mouse)
    {
        // Overlay icons (lights, cameras) take precedence over meshes.
        float best = 14.0f * 14.0f;
        UUID  icon = 0;
        for (const auto& [center, id] : m_Icons)
        {
            const float dx = center.x - mouse.x, dy = center.y - mouse.y;
            if (dx * dx + dy * dy < best)
                best = dx * dx + dy * dy, icon = id;
        }
        if (icon)
            return m_Scene->GetEntityByUUID(icon);
        const auto       hit  = SurfaceAt(mouse, false);
        Entity           part = m_Scene->GetEntityByUUID(hit.EntityID);
        Entity           root = m_Scene->GetEntityByUUID(hit.InstanceRoot);
        // The first click on a model selects the whole instance; clicking again inside
        // the selected instance selects the part under the cursor.
        Entity selected = m_Hierarchy.GetSelected();
        if (root && !(selected && m_Scene->GetPrefabInstanceRoot(selected) == root))
            part = root;
        return part;
    }

    void ViewportPanel::AcceptDrop()
    {
        if (OutsideDrop)
            FileDropTargets::Add({m_Min, m_Max}, [this](auto files, ImVec2 point) {
                std::optional<glm::vec3> position;
                if (!UsesSceneCamera())
                    position = DropPosition(point, {});
                OutsideDrop(std::move(files), position);
            });
        if (!ImGui::BeginDragDropTarget())
        {
            m_DragFile.clear();
            m_DropSlot.reset();
            return;
        }
        if (const auto* payload = Kans::AcceptPanelDrop("sprite_asset", ImGuiDragDropFlags_AcceptBeforeDelivery);
            payload && SpriteDrop)
        {
            auto id = AssetID::FromString(std::string(static_cast<const char*>(payload->Data), payload->DataSize));
            std::optional<glm::vec3> position;
            if (!UsesSceneCamera())
            {
                position = DropPosition(ImGui::GetMousePos(), {}, id);
                if (SnapPlacement())
                    DrawGuides();
            }
            if (payload->IsDelivery())
                SpriteDrop(id, position);
        }
        // Accepted every frame of the hover, so the model can be previewed where it would land.
        const auto* data = Kans::AcceptPanelDrop("asset_payload",
                                                        ImGuiDragDropFlags_AcceptBeforeDelivery |
                                                            ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
        if (data)
        {
            const auto file = std::filesystem::u8path(std::string(static_cast<const char*>(data->Data), size_t(data->DataSize)));
            if (file.extension() == ".material")
            {
                DragMaterial(file, data->IsDelivery());
                ImGui::EndDragDropTarget();
                return;
            }
            if (file != m_DragFile)
            {
                m_DragFile  = file;
                m_DragModel = m_ResolveModel && file.extension() != ".kans" ? m_ResolveModel(file) : AssetID {};
                m_DragSprite = Is2D() && m_ResolveSprite && !m_DragModel.IsValid() ? m_ResolveSprite(file) : AssetID {};
            }
            std::optional<glm::vec3> position;
            if (file.extension() != ".kans" && !UsesSceneCamera())
            {
                position = DropPosition(ImGui::GetMousePos(), m_DragModel, m_DragSprite);
                if (SnapPlacement())
                    DrawGuides();
                if (m_DragModel.IsValid())
                    m_Client->SetPreview(m_DragModel, glm::translate(glm::mat4(1.0f), *position));
            }
            if (data->IsDelivery())
            {
                m_DragFile.clear();
                if (m_FileDrop)
                    m_FileDrop(file, position);
            }
        }
        ImGui::EndDragDropTarget();
    }

    ScenePickHit ViewportPanel::SurfaceAt(ImVec2 mouse, bool materialDrop)
    {
        // The picker uses a bottom-left pixel origin.
        const glm::vec2 pixel(mouse.x - m_Min.x, mouse.y - m_Min.y);
        return m_Client->Pick(ViewProjection(),
                              {uint32_t(std::clamp(pixel.x, 0.0f, float(m_Size.x - 1))),
                               uint32_t(std::clamp(float(m_Size.y) - 1.0f - pixel.y, 0.0f, float(m_Size.y - 1)))},
                              materialDrop);
    }

    void ViewportPanel::DragMaterial(const std::filesystem::path& file, bool delivered)
    {
        m_DropSlot.reset();
        Entity part;
        SortPart renderer = SortPart::Entity;
        if (!UsesSceneCamera() && m_Scene)
        {
            const auto hit = SurfaceAt(ImGui::GetMousePos(), true);
            renderer       = hit.Part;
            part           = hit.MaterialSlot ? m_Scene->GetEntityByUUID(hit.EntityID) : Entity {};
            if (part)
                m_DropSlot = std::make_pair(hit.EntityID, *hit.MaterialSlot);
        }
        const auto material = file.stem().u8string();
        if (m_DropSlot)
        {
            const auto  slots = m_Scene->GetMeshSlots(part);
            const auto  slot  = m_DropSlot->second;
            std::string name  = renderer == SortPart::Tile                       ? "Tilemap" :
                                renderer == SortPart::Sprite                     ? "Sprite" :
                                slot < slots.size() && !slots[slot].Name.empty() ? slots[slot].Name :
                                                                                   "Slot " + std::to_string(slot + 1);
            ImGui::SetTooltip("%s  " ICON_FA_ARROW_LEFT "  %s\n%s",
                              name.c_str(),
                              material.c_str(),
                              EntityLabel(part).c_str());
        }
        else
            ImGui::SetTooltip("Drop %s on a model, sprite or tile", material.c_str());
        if (delivered)
        {
            if (m_DropSlot && m_MaterialDrop)
                m_MaterialDrop(part, renderer, m_DropSlot->second, file);
            m_DropSlot.reset();
            m_DragFile.clear();
        }
    }

    glm::vec3 ViewportPanel::DropPosition(ImVec2 mouse, AssetID model, AssetID sprite)
    {
        m_DropOrigin.reset();
        if (Is2D())
        {
            const auto plane = Plane();
            auto       point = plane.Project(GizmoView().RayAt({mouse.x, mouse.y}).Origin);
            m_DropOrigin     = plane.World(point);
            if (SnapPlacement())
            {
                if (m_SnapPlane.Neighbours)
                    m_SnapIndex.Build(*m_Scene, {}, plane, m_Client->HiddenInEditor());
                Gizmo::Frame2D frame {point, point, glm::mat2(0)};
                if (sprite.IsValid() && m_Scene->GetAssetManager())
                    if (auto data = m_Scene->GetAssetManager()->Request<SpriteAsset>(sprite); data.IsReady())
                    {
                        const auto size = data.Asset->Size();
                        frame.Center += data.Asset->Center(false, false);
                        frame.Axes = {{size.x, 0}, {0, size.y}};
                    }
                point += m_SnapIndex.Move(frame, {}, SnapStep(), GuideTolerance());
            }
            return plane.World(point);
        }
        const glm::vec2 pixel(mouse.x - m_Min.x, mouse.y - m_Min.y);
        const auto [origin, direction] = m_Camera.ScreenRay(pixel);
        // The surface under the cursor.
        const auto hit = SurfaceAt(mouse);
        Bounds bounds;
        if (model.IsValid() && m_Client->GetAssetCache())
            bounds = m_Client->GetAssetCache()->GetModelBounds(model);
        return ComputeDropPosition(origin, direction, hit.Position, bounds, m_Camera.GetDistance());
    }

    // ---------------------------------------------------------------------- navigation

    bool ViewportPanel::SnapPlacement() const
    {
        return Is2D() && !UsesSceneCamera() && m_GizmoSnap != ImGui::GetIO().KeyCtrl;
    }

    void ViewportPanel::SnapPlaced(Entity entity, bool snap)
    {
        if (!snap || !m_Scene || !m_Client || !entity || !Gizmo::CanTransform(*m_Scene, entity))
            return;
        const auto plane = Plane();
        if (m_SnapPlane.Neighbours)
            m_SnapIndex.Build(*m_Scene, {entity}, plane, m_Client->HiddenInEditor());
        const auto frame = Gizmo::ObjectFrame(*m_Scene, entity, plane, true);
        auto       world = m_Scene->GetWorldTransform(entity);
        world[3] += glm::vec4(plane.World(m_SnapIndex.Move(frame, {}, SnapStep(), GuideTolerance())), 0);
        m_Scene->SetWorldTransform(entity, world);
    }

    void ViewportPanel::Place2D(Entity entity)
    {
        if (!Is2D() || !m_Scene || UsesSceneCamera() || !entity || !Gizmo::CanTransform(*m_Scene, entity))
            return;
        auto plane = Plane();
        auto world = glm::translate(glm::mat4(1), plane.World(plane.Project(m_Camera.GetFocus())));
        if (plane.XZ)
            world = glm::rotate(world, -glm::half_pi<float>(), glm::vec3(1, 0, 0));
        m_Scene->SetWorldTransform(entity, world);
        SnapPlaced(entity, SnapPlacement());
    }

    void ViewportPanel::EditRectangle(const std::vector<Entity>& targets,
                                      Gizmo::RectHit             hit,
                                      glm::vec2                  delta,
                                      bool                       snap,
                                      bool                       shift,
                                      bool                       alt)
    {
        if (!m_Scene || !m_Client || UsesSceneCamera() || !Is2D())
            throw std::runtime_error("Open the 2D scene view first");
        for (auto e : targets)
        {
            if (m_Client->HiddenInEditor().count(e.GetUUID()) || !Gizmo::HasFrame(*m_Scene, e) ||
                !Gizmo::CanTransform(*m_Scene, e))
                throw std::runtime_error("Choose visible objects with a movable parent");
        }
        if (hit.Action == Gizmo::RectAction::Pivot &&
            (targets.size() != 1 || !targets.front().HasComponent<SpriteRendererComponent>() ||
             glm::determinant(m_Scene->GetWorldTransform(targets.front())) == 0))
            throw std::runtime_error("Choose one sprite with nonzero scale for a saved pivot");
        StartSnap(targets);
        if (hit.Action == Gizmo::RectAction::Resize && !glm::determinant(m_StartFrame.Axes))
            throw std::runtime_error("The rectangle has no width or height in this view");
        Gizmo::RectDrag drag;
        drag.Begin(*m_Scene, targets, Plane(), m_StartFrame, hit, {});
        drag.Update(delta, shift, alt, snap ? &m_SnapIndex : nullptr, SnapStep(), GuideTolerance(), m_SnapRotate);
        drag.End(false);
    }

    void ViewportPanel::HandleNavigation()
    {
        const ImGuiIO& io        = ImGui::GetIO();
        const bool     overCube  = ImGui::IsMouseHoveringRect(m_CubeMin, m_CubeMax, false);
        const bool     overImage = m_ImageHovered && !ImGui::IsAnyItemHovered() && !overCube;
        const bool     planar =
            Is2D() && !UsesSceneCamera() && !m_MeshTool.IsEditing(m_Hierarchy.GetSelected()) && !IsPaintingCloth();
        if (planar && (m_Playing || !CurrentPalette().Active(m_Hierarchy.GetSelected())))
            Select2D(
                overImage && !m_ModalThisFrame && (!m_Handles.WantsPointer() || m_Handles.Hot() == GizmoHandleId) &&
                m_Navigation == Navigation::None && (!IsGizmoDragging() || m_Gizmo.IsDragging() || m_RectOwnsPointer));
        // A modal transform owns the buttons (its clicks confirm or cancel it).
        if (m_Navigation == Navigation::None && overImage && !m_ModalThisFrame)
        {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !m_SwallowRightClick)
                m_Navigation = Is2D() ? Navigation::Pan : Navigation::Look;
            else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
                m_Navigation = Navigation::Pan;
            else if (!Is2D() && io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                m_Navigation = Navigation::Orbit;
            if (m_Navigation == Navigation::Look)
                Input::SetCursorMode(CursorMode::Disable);
            if (m_Navigation != Navigation::None)
                ImGui::SetWindowFocus();
            // A plain left click selects what is under the cursor.
            else if (!planar && !io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !m_Gizmo.WantsPointer() &&
                     !m_MeshTool.GetGizmo().WantsPointer() && !m_Handles.WantsPointer())
            {
                if (m_MeshTool.IsEditing(m_Hierarchy.GetSelected()) && !UsesSceneCamera())
                    m_MeshTool.Press(io.MousePos);
                else if (!IsPaintingCloth())
                    PickAt(io.MousePos);
            }
        }

        switch (m_Navigation)
        {
            case Navigation::Look:
            {
                if (!ImGui::IsMouseDown(ImGuiMouseButton_Right))
                    break;
                m_Camera.Look({io.MouseDelta.x, io.MouseDelta.y});
                const auto axis = [](ImGuiKey positive, ImGuiKey negative) {
                    return (ImGui::IsKeyDown(positive) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(negative) ? 1.0f : 0.0f);
                };
                const glm::vec3 direction(axis(ImGuiKey_D, ImGuiKey_A), axis(ImGuiKey_E, ImGuiKey_Q), axis(ImGuiKey_W, ImGuiKey_S));
                if (direction != glm::vec3(0.0f))
                    m_Camera.Fly(direction * (io.KeyShift ? 3.0f : 1.0f), io.DeltaTime);
                if (io.MouseWheel != 0.0f)
                    m_Camera.SetFlySpeed(m_Camera.GetFlySpeed() * std::pow(1.2f, io.MouseWheel));
                return;
            }
            case Navigation::Orbit:
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    m_Camera.Orbit({io.MouseDelta.x, io.MouseDelta.y});
                    return;
                }
                break;
            case Navigation::Pan:
                if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
                    (Is2D() && ImGui::IsMouseDown(ImGuiMouseButton_Right)))
                {
                    glm::vec2 delta(io.MouseDelta.x, io.MouseDelta.y);
                    if (Is2D())
                    {
                        const auto view = GizmoView();
                        delta *= view.UnitsPerPixel(m_Camera.GetFocus()) / m_Camera.UnitsPerPixel();
                    }
                    m_Camera.Pan(delta);
                    return;
                }
                break;
            case Navigation::None:
                if (overImage && io.MouseWheel != 0.0f)
                {
                    if (Is2D())
                    {
                        glm::vec2 pixel = ImagePixel(io.MousePos);
                        if (m_Client->ShowPixels)
                        {
                            auto view   = GizmoView();
                            auto anchor = Plane().Project(view.RayAt({io.MousePos.x, io.MousePos.y}).Origin);
                            auto offset = (anchor - Plane().Project(m_Camera.GetFocus())) / m_Camera.UnitsPerPixel();
                            pixel       = glm::vec2(m_Size) * .5f + offset * glm::vec2(1, -1);
                        }
                        m_Camera.ZoomAt(pixel, io.MouseWheel, KansFileSystem::Sorting().PixelsPerUnit);
                    }
                    else
                        m_Camera.Dolly(io.MouseWheel);
                }
                return;
        }
        // The navigating button was released.
        if (m_Navigation == Navigation::Look)
            Input::SetCursorMode(CursorMode::Normal);
        m_Navigation = Navigation::None;
    }

    DragCapture ViewportPanel::Capture() const
    {
        DragCapture capture;
        capture.Modal    = m_Modal.IsActive();
        capture.Dragging = !capture.Modal && IsGizmoDragging();
        // A VFX point handle under the cursor: X, Y or Z held as the drag starts picks its axis.
        if (m_VfxHandles && m_Handles.Hot() != 0)
            for (const auto& d : m_VfxHandles->GetGizmos().Handles())
                if (d.Id == m_Handles.Hot() && d.Interactive && d.What == VfxGizmos::Kind::Point)
                    capture.AxisHandleHot = true;
        return capture;
    }

    void ViewportPanel::OrderSelection(Gizmo::OrderChange change)
    {
        if (m_Client && m_Scene && !IsGizmoDragging())
            Gizmo::ChangeOrder(*m_Scene,
                               m_Hierarchy.GetSelection(),
                               m_Client->HiddenInEditor(),
                               m_Client->GetLastResult().View,
                               change);
    }

    void ViewportPanel::HandleShortcuts()
    {
        const ImGuiIO& io = ImGui::GetIO();
        // A modal transform takes the keys (axis letters, digits, Tab, Backspace) this frame.
        if ((!m_Hovered && !m_Focused) || io.WantTextInput || m_Navigation != Navigation::None || m_ModalThisFrame ||
            (!m_Focused && Widgets::ViewKeysTakenElsewhere()))
            return;
        // Keys a drag holds (DragCapture) reach no shortcut here.
        const DragCapture capture = Capture();
        const auto pressed = [&](ImGuiKey key) { return ImGui::IsKeyPressed(key, false) && !capture.Captures(key, io.KeyCtrl); };
        if (capture.Active())
            return;
        m_MeshTool.HandleShortcuts(m_Hierarchy.GetSelected());
        // With the Hierarchy focused it takes the entity keys itself.
        const bool entityKeys = !m_Hierarchy.HasFocus();
        if (entityKeys && !m_MeshTool.IsEditing(m_Hierarchy.GetSelected()))
        {
            // Entity actions on the selection, as in the Hierarchy.
            if (io.KeyCtrl && pressed(ImGuiKey_D))
                m_Hierarchy.DuplicateSelection();
            if (io.KeyCtrl && pressed(ImGuiKey_C))
                m_Hierarchy.CopySelection();
            if (io.KeyCtrl && pressed(ImGuiKey_X))
                m_Hierarchy.CutSelection();
            if (io.KeyCtrl && pressed(ImGuiKey_V))
                m_Hierarchy.Paste();
            if (!io.KeyCtrl && pressed(ImGuiKey_Delete))
                m_Hierarchy.DeleteSelection();
        }
        if (io.KeyCtrl)
            return;
        // H hides the selection in this view (or shows it again), Alt+H shows everything,
        // Shift+H toggles the selection's Active flag.
        if (entityKeys && pressed(ImGuiKey_H))
        {
            if (io.KeyAlt)
                m_Hierarchy.ShowAll();
            else if (io.KeyShift)
                m_Hierarchy.ToggleSelectionActive();
            else
                m_Hierarchy.ToggleSelectionVisibility();
        }
        if (!io.KeyAlt && !io.KeyShift && pressed(ImGuiKey_F6) && !UsesSceneCamera() && !m_Playing)
            Set2D(!Is2D());
        if (Is2D() && !UsesSceneCamera() && !m_Playing && !io.KeyAlt)
        {
            if (pressed(ImGuiKey_RightBracket))
                OrderSelection(io.KeyShift ? Gizmo::OrderChange::Front : Gizmo::OrderChange::Forward);
            if (pressed(ImGuiKey_LeftBracket))
                OrderSelection(io.KeyShift ? Gizmo::OrderChange::Back : Gizmo::OrderChange::Backward);
        }
        if (pressed(ImGuiKey_Q))
            m_Tool = Tool::Select;
        if (pressed(ImGuiKey_W))
            m_Tool = Tool::Move;
        if (pressed(ImGuiKey_E))
            m_Tool = Tool::Rotate;
        // Over the view R rotates modally (Blender); elsewhere, or by preference, it picks the scale tool.
        if (pressed(ImGuiKey_R) && (m_RPicksScaleTool || !m_ImageHovered))
            m_Tool = Tool::Scale;
        if (Is2D() && !m_Playing && !UsesSceneCamera() && pressed(ImGuiKey_T) && !io.KeyShift && !io.KeyAlt)
            m_Tool = Tool::Rectangle;
        if (pressed(ImGuiKey_Y))
            m_Tool = Tool::Transform;
        if (pressed(ImGuiKey_F))
            FocusSelection();
    }

    static std::vector<Entity>
    TransformSelection(HierarchyPanel& hierarchy, Scene& scene, const ViewportClient& client, bool planar)
    {
        auto targets = hierarchy.TopMostSelected();
        if (planar)
        {
            const auto& hidden = client.HiddenInEditor();
            targets.erase(std::remove_if(targets.begin(),
                                         targets.end(),
                                         [&](Entity e) {
                                             if (hidden.count(e.GetUUID()))
                                                 return true;
                                             return !Gizmo::HasFrame(scene, e) || !Gizmo::CanTransform(scene, e);
                                         }),
                          targets.end());
        }
        return targets;
    }

    void ViewportPanel::FocusSelection()
    {
        Entity selected = m_Hierarchy.GetSelected();
        if (!selected || !m_Scene)
            return;
        // Frame the selected entity with its children.
        Bounds                      bounds;
        std::function<void(Entity)> visit = [&](Entity entity) {
            // World bounds already include the entity's meshes and descendants; entities
            // without geometry (lights, cameras, empty entities) contribute their position.
            // A prefab's empty nodes (e.g. skeleton joints) are not framed: only what renders.
            const Bounds world = m_Scene->GetWorldBounds(entity);
            if (world.IsValid())
                bounds.Expand(world);
            else if (!entity.HasComponent<PrefabOwnedComponent>())
                bounds.Expand(glm::vec3(m_Scene->GetWorldTransform(entity)[3]));
            for (Entity child : m_Scene->GetChildren(entity))
                visit(child);
        };
        if (Is2D())
        {
            for (auto e : m_Hierarchy.TopMostSelected())
            {
                visit(e);
                auto frame = Gizmo::ObjectFrame(*m_Scene, e, Plane());
                auto depth = Plane().Depth(m_Scene->GetWorldTransform(e)[3]);
                bounds.Expand(Plane().World(frame.Center - frame.Extent(), depth));
                bounds.Expand(Plane().World(frame.Center + frame.Extent(), depth));
            }
        }
        else
            visit(selected);
        m_Camera.Focus(bounds.Center(), std::max(bounds.Radius(), 0.5f));
    }

    // ---------------------------------------------------------------------- overlays

    bool ViewportPanel::ToScreen(const glm::vec3& point, ImVec2& screen) const
    {
        if (m_Client && m_Client->ShowPixels && !UsesSceneCamera())
        {
            const auto projected = GizmoView().ToScreen(point);
            if (!projected)
                return false;
            screen = {projected->x, projected->y};
            return true;
        }
        const glm::vec4 clip = ViewProjection() * glm::vec4(point, 1.0f);
        if (clip.w <= 1e-4f)
            return false;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        screen = {m_Min.x + (ndc.x * 0.5f + 0.5f) * (m_Max.x - m_Min.x),
                  m_Min.y + (0.5f - ndc.y * 0.5f) * (m_Max.y - m_Min.y)};
        return true;
    }

    namespace
    {
        void DrawProbeSphere(ImDrawList&                      draw,
                             ImVec2                           center,
                             const glm::mat3&                 cameraToWorld,
                             const TextureData&               data,
                             const IrradianceVolumeComponent& p,
                             uint32_t                         count,
                             uint32_t                         index)
        {
            glm::vec3  sh[9] {};
            const bool l2 = p.SHOrder == IrradianceOrder::L2;
            for (int k = 0; k < (l2 ? 27 : 12); ++k)
            {
                uint16_t half;
                std::memcpy(&half, data.Mips[0].Pixels.data() + 8 * (index + count * (k / 4)) + 2 * (k % 4), 2);
                sh[k / 3][k % 3] = glm::unpackHalf1x16(half);
            }
            uint16_t validity = 0;
            if (l2)
                std::memcpy(&validity, data.Mips[0].Pixels.data() + 8 * (index + 6 * count) + 6, 2);
            if (l2 ? glm::unpackHalf1x16(validity) <= 0 : sh[0].r < 0)
            {
                draw.AddCircleFilled(center, 4, IM_COL32(255, 0, 0, 255));
                return;
            }
            for (int row = -4; row < 4; ++row)
                for (int column = -4; column < 4; ++column)
                {
                    glm::vec2 uv(column + .5f, -row - .5f);
                    float     radius = glm::dot(uv, uv);
                    if (radius >= 16)
                        continue;
                    glm::vec3 n   = cameraToWorld * glm::vec3(uv, std::sqrt(16.f - radius)) * .25f;
                    auto      rgb = .886227f * sh[0] + 1.023327f * (n.y * sh[1] + n.z * sh[2] + n.x * sh[3]);
                    if (l2)
                        rgb += .858086f * (n.x * n.y * sh[4] + n.y * n.z * sh[5] + n.x * n.z * sh[7]) +
                               .247708f * (3 * n.z * n.z - 1) * sh[6] + .429043f * (n.x * n.x - n.y * n.y) * sh[8];
                    rgb     = glm::sqrt(glm::clamp(rgb * p.Intensity, 0.f, 1.f));
                    float x = center.x + column, y = center.y + row;
                    draw.AddRectFilled(
                        {x, y}, {x + 1, y + 1}, ImGui::ColorConvertFloat4ToU32({rgb.r, rgb.g, rgb.b, 1}));
                }
        }
    } // namespace

    void ViewportPanel::DrawSceneOverlays()
    {
        m_Icons.clear();
        const auto& hidden = m_Client->HiddenInEditor();
        if ((!m_ShowIcons && !m_ShowProbes && !m_ShowVolumes && !m_ShowCameraProbes) || m_GameView || UsesSceneCamera())
            return;
        ImDrawList*  draw     = ImGui::GetWindowDrawList();
        const UUID   selected = m_Hierarchy.GetSelected() ? m_Hierarchy.GetSelected().GetUUID() : UUID(0);
        const ImU32  line     = IM_COL32(230, 230, 230, 170);
        const ImU32  accent   = IM_COL32(255, 160, 40, 255);
        const auto   segment  = [&](const glm::vec3& a, const glm::vec3& b, ImU32 color) {
            ImVec2 sa, sb;
            if (ToScreen(a, sa) && ToScreen(b, sb))
                draw->AddLine(sa, sb, color, 1.5f);
        };
        auto drawRealtime = [&](DynamicGIStorage& gi, UUID gridId, float intensity, ImU32 tint) {
            gi.ShowSamples = true;
            for (auto& volume : gi.Grids)
            {
                if (volume.Id != gridId || gi.DebugAtlas.empty()) continue;
                auto count = volume.Lattice.Count();
                for (uint32_t i = 0; i < count; i += (count + 255) / 256)
                {
                    // The scrolling camera grid stores cells in a toroidal atlas.
                    const auto& grid = volume.Lattice;
                    const auto size = grid.Size;
                    glm::ivec3 cell(i % size.x, i / size.x % size.y, i / (size.x * size.y));
                    if (!volume.Id)
                    {
                        auto shift = glm::ivec3(glm::round(glm::vec3(grid.Basis[3]) / grid.Spacing));
                        cell = ((cell + shift) % size + size) % size;
                    }
                    int id = gi.Data.Volumes[volume.Slot].SlotPriority.z +
                             cell.x + size.x * (cell.y + size.y * cell.z);
                    glm::vec4 state;
                    std::memcpy(&state, gi.DebugAtlas.data() + 16 * id, 16);
                    ImVec2 center;
                    if (!ToScreen(volume.Lattice.Position(i) + glm::vec3(state), center)) continue;
                    if (state.w <= 0)
                        draw->AddCircleFilled(center, 4, IM_COL32(128, 128, 128, 255));
                    else for (int y = -4; y < 4; ++y)
                        for (int x = -4; x < 4; ++x)
                        {
                            glm::vec2 uv(x + .5f, -y - .5f);
                            float r = glm::dot(uv, uv);
                            if (r >= 16) continue;
                            auto n = glm::transpose(glm::mat3(m_Camera.GetViewMatrix())) *
                                     glm::vec3(uv, std::sqrt(16.f - r));
                            uv = glm::vec2(n) / (std::abs(n.x)+std::abs(n.y)+std::abs(n.z));
                            if (n.z < 0) uv = (1.f-glm::abs(glm::vec2(uv.y,uv.x)))*glm::sign(uv);
                            glm::ivec2 xy(uv*4.f+5.f);
                            uint16_t rgb[3];
                            std::memcpy(rgb, gi.DebugAtlas.data()+16*gi.Data.Counts.y+
                                        8*(id*100+xy.x+10*xy.y), 6);
                            auto channel = [&](int k) {
                                return std::sqrt(std::clamp(glm::unpackHalf1x16(rgb[k])*intensity,0.f,1.f));
                            };
                            draw->AddRectFilled({center.x+x,center.y+y},{center.x+x+1,center.y+y+1},
                                ImGui::ColorConvertFloat4ToU32({channel(0),channel(1),channel(2),1}));
                        }
                    draw->AddCircle(center, 4, tint);
                }
            }
        };
        if (m_ShowCameraProbes && m_Scene->GetRenderWorld().DynamicGI)
            drawRealtime(*m_Scene->GetRenderWorld().DynamicGI, UUID(0), 1.f, accent);
        if (m_Client && m_Client->SortingColours)
            if (Entity picked = m_Hierarchy.GetSelected(); picked && !hidden.count(picked.GetUUID()))
            {
                ImVec2 centre;
                if (ToScreen(glm::vec3(m_Scene->GetWorldTransform(picked)[3]), centre))
                {
                    const auto& sorting = KansFileSystem::Sorting();
                    const auto  label   = sorting.Layers[sorting.Rank(SortingLayerValue(picked))].Name + "  " +
                                       std::to_string(ReadSortingOrder(picked));
                    draw->AddText({centre.x, centre.y - ImGui::GetTextLineHeight()}, IM_COL32_WHITE, label.c_str());
                }
            }
        // The selected animated model's skeleton: a line from each joint to its parent.
        if (Entity picked = m_Hierarchy.GetSelected(); m_ShowIcons && picked && !hidden.count(picked.GetUUID()))
        {
            Entity root = m_Scene->GetPrefabInstanceRoot(picked);
            root        = root ? root : picked;
            if (root.HasComponent<AnimatorComponent>())
            {
                const auto& animator = root.GetComponent<AnimatorComponent>();
                if (animator.SkeletonSource)
                {
                    const auto& joints = animator.SkeletonSource->GetData().Joints;
                    for (size_t j = 0; j < joints.size() && j < animator.JointEntities.size(); ++j)
                    {
                        const int32_t parent = joints[j].Parent;
                        if (parent < 0 || size_t(parent) >= animator.JointEntities.size())
                            continue;
                        Entity bone = m_Scene->GetEntityByUUID(animator.JointEntities[j]);
                        Entity up   = m_Scene->GetEntityByUUID(animator.JointEntities[parent]);
                        if (!bone || !up || hidden.count(bone.GetUUID()) || hidden.count(up.GetUUID()))
                            continue;
                        const glm::vec3 a = glm::vec3(m_Scene->GetWorldTransform(up)[3]);
                        const glm::vec3 b = glm::vec3(m_Scene->GetWorldTransform(bone)[3]);
                        ImVec2          sa, sb;
                        if (ToScreen(a, sa) && ToScreen(b, sb))
                        {
                            draw->AddLine(sa, sb, IM_COL32(90, 200, 255, 220), 2.0f);
                            draw->AddCircleFilled(sb, 2.5f, IM_COL32(90, 200, 255, 255));
                        }
                    }
                }
            }
        }
        draw->PushClipRect(m_Min, m_Max, true);
        std::function<void(Entity, bool)> visit = [&](Entity entity, bool parentSelected) {
            if (hidden.count(entity.GetUUID()))
                return;
            const bool drawLight = ShowLightHelpers(m_ShowVolumes, m_Hierarchy.IsSelected(entity), parentSelected);
            for (Entity child : m_Scene->GetChildren(entity))
                visit(child, drawLight);
            if (entity.GetUUID() == selected && entity.HasComponent<VolumeComponent>())
                DrawVolumeShell(entity.GetComponent<VolumeComponent>(), m_Scene->GetWorldTransform(entity),
                                [&](glm::vec3 a, glm::vec3 b, bool outer) {
                                    segment(a, b, outer ? line : accent);
                                });
            if (m_ShowVolumes && entity.HasComponent<IrradianceVolumeComponent>())
            {
                auto&          p     = entity.GetComponent<IrradianceVolumeComponent>();
                auto&          world = m_Scene->GetRenderWorld();
                IrradianceGrid grid(
                    p, m_Scene->GetWorldTransform(entity), world.Settings.IrradianceVolumes.MaxProbesPerVolume);
                auto tint = entity.GetUUID() == selected ? accent : line;
                for (int inner = 0; inner < 2; ++inner)
                {
                    auto      extent = glm::max(grid.Extents - float(inner) * p.BlendDistance, glm::vec3(0));
                    glm::vec3 corners[8];
                    for (int i = 0; i < 8; ++i)
                    {
                        corners[i] = grid.Basis *
                                     glm::vec4(extent * glm::vec3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1), 1);
                        for (int bit : {1, 2, 4})
                            if (i & bit)
                                segment(corners[i],
                                        corners[i ^ bit],
                                        inner ? (tint & 0xffffffu) | IM_COL32(0, 0, 0, 90) : tint);
                    }
                }
                if (m_ShowVolumeSamples && entity.GetUUID() == selected &&
                    p.Mode == IrradianceVolumeMode::Realtime && world.DynamicGI)
                {
                    drawRealtime(*world.DynamicGI, selected, p.Intensity, tint);
                }
                else if (m_ShowVolumeSamples && entity.GetUUID() == selected && p.Baked.IsValid() && world.GetAssetManager())
                {
                    auto request = world.GetAssetManager()->Request<TextureAsset>(p.Baked);
                    if (request.IsReady())
                    {
                        auto& data  = request.Asset->GetData();
                        auto  count = grid.Count();
                        if (data.Kind == TextureKind::Volume3D && data.Format == TexturePixelFormat::RGBA16Float &&
                            !data.Mips.empty() &&
                            data.Mips[0].Pixels.size() == size_t(count) * (p.SHOrder == IrradianceOrder::L2 ? 56 : 24))
                            for (uint32_t i = 0; i < count; i += (count + 255) / 256)
                            {
                                ImVec2 center;
                                if (!ToScreen(grid.Position(i), center))
                                    continue;
                                DrawProbeSphere(*draw,
                                                center,
                                                glm::transpose(glm::mat3(m_Camera.GetViewMatrix())),
                                                data,
                                                p,
                                                count,
                                                i);
                                draw->AddCircle(center, 4, tint);
                            }
                    }
                }
            }
            if (m_ShowProbes && entity.HasComponent<ReflectionProbeComponent>())
            {
                auto&      p      = entity.GetComponent<ReflectionProbeComponent>();
                auto       matrix = m_Scene->GetWorldTransform(entity);
                auto       point  = [&](glm::vec3 v) { return glm::vec3(matrix * glm::vec4(v, 1)); };
                const auto tint   = entity.GetUUID() == selected ? accent : line;
                const auto dim    = (tint & 0xffffffu) | IM_COL32(0, 0, 0, 90);
                auto       box    = [&](glm::vec3 e, glm::vec3 offset, ImU32 color) {
                    glm::vec3 corners[8];
                    for (int i = 0; i < 8; ++i)
                    {
                        corners[i] =
                            point(offset + glm::vec3(i & 1 ? e.x : -e.x, i & 2 ? e.y : -e.y, i & 4 ? e.z : -e.z));
                        for (int bit : {1, 2, 4})
                            if (i & bit)
                                segment(corners[i], corners[i ^ bit], color);
                    }
                };
                glm::vec3 scale(glm::length(matrix[0]), glm::length(matrix[1]), glm::length(matrix[2]));
                if (p.Shape == ReflectionProbeShape::Box)
                {
                    box(p.Extents, {}, tint);
                    box(glm::max(glm::vec3(0), p.Extents - p.BlendDistance / glm::max(scale, glm::vec3(.001f))),
                        {},
                        dim);
                    if (p.BoxProjection && p.SeparateProjection)
                        box(p.ProjectionExtents, p.ProjectionOffset, accent);
                }
                else
                {
                    float radius = p.Radius * std::max({scale.x, scale.y, scale.z});
                    for (int axis = 0; axis < 3; ++axis)
                        for (float r : {radius, std::max(0.f, radius - p.BlendDistance)})
                        {
                            glm::vec3 last {};
                            for (int i = 0; i <= 48; ++i)
                            {
                                float     a = i * 6.2831853f / 48;
                                glm::vec3 v(matrix[3]);
                                v[axis] += r * std::cos(a);
                                v[(axis + 1) % 3] += r * std::sin(a);
                                if (i)
                                    segment(last, v, r == radius ? tint : dim);
                                last = v;
                            }
                        }
                }
                ImVec2 marker;
                if (ToScreen(point(p.CaptureOffset), marker))
                    draw->AddCircleFilled(marker, 4, tint);
            }
            if (!m_ShowIcons)
                return;
            const char* icon = entity.HasComponent<CameraComponent>()        ? ICON_FA_VIDEO :
                               entity.HasComponent<DirLightComponent>()      ? ICON_FA_SUN :
                               entity.HasComponent<PointLightComponent>()    ? ICON_FA_LIGHTBULB :
                               entity.HasComponent<SpotLightComponent>()     ? ICON_FA_LIGHTBULB :
                               entity.HasComponent<AreaLightComponent>()     ? ICON_FA_LIGHTBULB :
                               entity.HasComponent<AudioSourceComponent>()   ? ICON_FA_VOLUME_HIGH :
                               entity.HasComponent<AudioListenerComponent>() ? ICON_FA_HEADPHONES :
                                                                               nullptr;
            if (!icon)
                return;
            const glm::mat4 world  = m_Scene->GetWorldTransform(entity);
            const glm::vec3 origin = glm::vec3(world[3]);
            const bool      chosen = entity.GetUUID() == selected;
            const ImU32     color  = chosen ? accent : line;
            if (entity.HasComponent<CameraComponent>())
            {
                // Frustum to a short display distance.
                auto&           camera = entity.GetComponent<CameraComponent>().SceneCamera;
                const float     aspect = std::max(camera.GetAspectRatio(), 0.01f);
                const glm::mat4 projection =
                    camera.GetProjectionType() == SceneCamera::ProjectionType::Perspective ?
                        glm::perspective(glm::radians(camera.GetPerspectiveVerticalFOV()), aspect, 0.1f, 2.0f) :
                        glm::ortho(-camera.GetOrthographicSize() * aspect * 0.5f,
                                   camera.GetOrthographicSize() * aspect * 0.5f,
                                   -camera.GetOrthographicSize() * 0.5f,
                                   camera.GetOrthographicSize() * 0.5f,
                                   0.0f,
                                   2.0f);
                const glm::mat4 inverse = world * glm::inverse(projection);
                glm::vec3       corners[8];
                for (int i = 0; i < 8; ++i)
                {
                    const glm::vec4 point = inverse * glm::vec4((i & 1) ? 1 : -1, (i & 2) ? 1 : -1, (i & 4) ? 1 : -1, 1);
                    corners[i]            = glm::vec3(point) / point.w;
                }
                if (chosen)
                {
                    const auto  post  = camera.ResolvePostProcess(m_Scene->GetPostProcessSettings());
                    const auto& d     = post.DepthOfField;
                    auto        plane = [&](float distance) {
                        const float h =
                            camera.GetProjectionType() == SceneCamera::ProjectionType::Perspective ?
                                std::tan(glm::radians(camera.GetPerspectiveVerticalFOV()) * .5f) * distance :
                                camera.GetOrthographicSize() * .5f;
                        glm::vec3 points[4];
                        for (int i = 0; i < 4; ++i)
                            points[i] = glm::vec3(
                                world * glm::vec4((i & 1) ? h * aspect : -h * aspect, (i & 2) ? h : -h, -distance, 1));
                        segment(points[0], points[1], accent);
                        segment(points[1], points[3], accent);
                        segment(points[3], points[2], accent);
                        segment(points[2], points[0], accent);
                    };
                    if (d.Mode == DepthOfFieldMode::Physical)
                        plane(d.ResolveFocusDistance(*m_Scene, glm::inverse(world)));
                    if (d.Mode == DepthOfFieldMode::Manual)
                    {
                        plane(d.NearFocus);
                        plane(d.FarFocus);
                    }
                }
                const int edges[12][2] = {{0, 1}, {1, 3}, {3, 2}, {2, 0}, {4, 5}, {5, 7},
                                          {7, 6}, {6, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
                for (const auto& edge : edges)
                    segment(corners[edge[0]], corners[edge[1]], color);
            }
            if (drawLight && entity.HasComponent<DirLightComponent>())
            {
                // The light's direction, rotated with the entity.
                glm::vec3 direction = entity.GetComponent<DirLightComponent>().Direction;
                direction = glm::length(direction) > 1e-4f ? glm::normalize(glm::mat3(world) * direction) : glm::vec3(0, -1, 0);
                segment(origin, origin + direction * 1.5f, color);
            }
            if (drawLight && entity.HasComponent<PointLightComponent>())
            {
                const float range = entity.GetComponent<PointLightComponent>().Range;
                const glm::mat3 axes(1.f);
                for (int axis = 0; axis < 3 && range > 0; ++axis)
                {
                    auto point = [&](float angle) {
                        return origin + range * (axes[axis] * std::cos(angle) + axes[(axis + 1) % 3] * std::sin(angle));
                    };
                    for (int i = 0; i < 64; ++i)
                        segment(point(i * LightPi / 32), point((i + 1) * LightPi / 32), color);
                }
            }
            if (drawLight && entity.HasComponent<SpotLightComponent>())
            {
                const auto& spot = entity.GetComponent<SpotLightComponent>();
                glm::vec3   aim  = -glm::vec3(world[2]);
                aim              = glm::length(aim) > 1e-6f ? glm::normalize(aim) : glm::vec3(0, 0, -1);
                auto right =
                    glm::normalize(glm::cross(aim, std::abs(aim.y) < .99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
                auto  up    = glm::cross(right, aim);
                float range = std::max(0.0f, spot.Range);
                auto  end   = origin + aim * range;
                segment(origin, end, color);
                for (float angle : {spot.InnerConeAngle, spot.OuterConeAngle})
                {
                    float radians = glm::radians(std::clamp(angle, 0.0f, 89.0f));
                    end           = origin + aim * (range * std::cos(radians));
                    float radius  = range * std::sin(radians);
                    for (int i = 0; i < 32; ++i)
                    {
                        float a = i * 2 * LightPi / 32, b = (i + 1) * 2 * LightPi / 32;
                        auto  p = end + radius * (right * std::cos(a) + up * std::sin(a));
                        auto  q = end + radius * (right * std::cos(b) + up * std::sin(b));
                        segment(p, q, color);
                        if (i % 8 == 0)
                            segment(origin, p, color);
                    }
                }
            }
            if (drawLight && entity.HasComponent<AreaLightComponent>())
            {
                const auto& light = entity.GetComponent<AreaLightComponent>();
                auto [right, up]  = AreaLightAxes(world);
                auto  aim         = -glm::cross(right, up);
                float range       = std::max(0.f, light.Range);
                segment(origin, origin + aim * std::min(range, 1.5f), color);
                if (light.TwoSided)
                    segment(origin, origin - aim * std::min(range, 1.5f), color);
                if (light.Shape == AreaLightShape::Rectangle)
                {
                    glm::vec3 x = right * light.Width * .5f, y = up * light.Height * .5f;
                    glm::vec3 p[] = {origin - x - y, origin + x - y, origin + x + y, origin - x + y};
                    for (int i = 0; i < 4; ++i)
                        segment(p[i], p[(i + 1) % 4], color);
                }
                for (int i = 0; i < 64; ++i)
                {
                    float a = i * 2 * LightPi / 64, b = (i + 1) * 2 * LightPi / 64;
                    auto  ring = [&](glm::vec3 x, glm::vec3 y, float r) {
                        segment(origin + r * (x * std::cos(a) + y * std::sin(a)),
                                origin + r * (x * std::cos(b) + y * std::sin(b)),
                                color);
                    };
                    if (light.Shape == AreaLightShape::Disc)
                        ring(right, up, light.Radius);
                    ring(right, up, range);
                    ring(right, aim, range);
                    ring(up, aim, range);
                }
            }
            ImVec2 center;
            if (!ToScreen(origin, center))
                return;
            draw->AddCircleFilled(center, 12.0f, chosen ? IM_COL32(90, 55, 10, 230) : IM_COL32(25, 25, 25, 200));
            draw->AddCircle(center, 12.0f, color, 0, 1.5f);
            const ImVec2 size = ImGui::CalcTextSize(icon);
            draw->AddText({center.x - size.x * 0.5f, center.y - size.y * 0.5f}, color, icon);
            m_Icons.emplace_back(center, entity.GetUUID());
        };
        for (Entity entity : m_Scene->GetRootEntities())
            visit(entity, false);
        draw->PopClipRect();
    }

    void ViewportPanel::DrawViewCube()
    {
        using EditorTheme::Px;
        m_CubeMin = m_CubeMax = {};
        const ImGuiIO& io = ImGui::GetIO();
        if (Is2D())
            return;
        if (UsesSceneCamera())
        {
            // Hidden, but an alignment in progress still finishes.
            m_ViewCube.Animate(m_Camera, io.DeltaTime);
            if (const char* name = m_ViewCube.TakeFinishedViewName())
                m_ViewName = name;
            return;
        }
        const float     half   = Px(ViewCubeHalf);
        const float     reach  = half * 1.9f; // The turned cube's corners, with room to grab around them.
        const glm::vec2 centre = ViewCubeCentre();
        m_CubeMin              = {centre.x - reach, centre.y - reach};
        m_CubeMax              = {centre.x + reach, centre.y + reach};
        const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
        Gizmo::ViewCubeInput input;
        input.Mouse     = mouse;
        input.Over      = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(m_CubeMin, m_CubeMax, false) &&
                     glm::length(mouse - centre) <= reach && !IsGizmoDragging() && m_Navigation == Navigation::None;
        input.Pressed   = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        input.Down      = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        input.DeltaTime = io.DeltaTime;
        m_ViewCube.Update(m_Camera, centre, half, input);
        if (const char* name = m_ViewCube.TakeFinishedViewName())
            m_ViewName = name;

        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (input.Over || m_ViewCube.IsPressed())
            draw->AddCircleFilled({centre.x, centre.y}, reach, IM_COL32(255, 255, 255, 22), 48);
        // Cells back to front: a neutral face in the middle, darker edge and corner cells, the
        // hovered direction (a face, or an edge or corner across its faces) in the accent colour.
        const auto hovered = m_ViewCube.GetHovered();
        const auto shade   = [](glm::vec3 c, float facing, float alpha) {
            const glm::vec3 lit = glm::clamp(c * (0.62f + 0.38f * facing), 0.0f, 1.0f);
            return IM_COL32(int(lit.r * 255), int(lit.g * 255), int(lit.b * 255), int(alpha * 255));
        };
        static const glm::vec3 axisTint[3] = {{0.92f, 0.25f, 0.27f}, {0.45f, 0.80f, 0.18f}, {0.24f, 0.52f, 0.96f}};
        for (const auto& cell : m_ViewCube.GetCells())
        {
            const glm::ivec3 d      = cell.Direction;
            const bool       isFace = std::abs(d.x) + std::abs(d.y) + std::abs(d.z) == 1;
            glm::vec3        color  = glm::mix(glm::vec3(isFace ? 0.40f : 0.30f), axisTint[cell.Face % 3], 0.16f);
            if (hovered && *hovered == d)
                color = glm::vec3(0.30f, 0.62f, 1.0f) / 0.62f; // The accent, lit the same on every face.
            ImVec2 points[4];
            for (int k = 0; k < 4; ++k)
                points[k] = {cell.Screen[size_t(k)].x, cell.Screen[size_t(k)].y};
            draw->AddConvexPolyFilled(points, 4, shade(color, cell.Facing, 0.94f));
            draw->AddPolyline(points, 4, IM_COL32(20, 21, 24, 150), ImDrawFlags_Closed, Px(1.0f));
        }
        // The labels on the faces turned toward the camera.
        ImFont* font = ImGui::GetFont();
        for (const auto& label : m_ViewCube.GetLabels())
        {
            if (label.Facing < 0.3f)
                continue;
            // Fitted into the face's width on the screen.
            float left = FLT_MAX, right = -FLT_MAX;
            for (const auto& cell : m_ViewCube.GetCells())
                if (cell.Face == label.Face)
                    for (const auto& corner : cell.Screen)
                        left = std::min(left, corner.x), right = std::max(right, corner.x);
            float        size   = ImGui::GetFontSize() * 0.8f;
            const ImVec2 full   = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label.Text);
            size *= std::min(1.0f, 0.86f * (right - left) / std::max(full.x, 1.0f));
            if (size < ImGui::GetFontSize() * 0.45f)
                continue;
            const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label.Text);
            const int    alpha  = int(255 * glm::clamp((label.Facing - 0.3f) / 0.35f, 0.0f, 1.0f));
            draw->AddText(font, size, {label.Screen.x - extent.x * 0.5f, label.Screen.y - extent.y * 0.5f},
                          IM_COL32(235, 236, 240, alpha), label.Text);
        }
        if (hovered && !m_ViewCube.IsPressed())
        {
            const glm::ivec3 d = *hovered;
            if (const auto face = Gizmo::FaceView(d))
                ImGui::SetTooltip("View from the %s (click again for the opposite side; drag to orbit)",
                                  Gizmo::ViewCubeFaceName(d.x > 0 ? 0 : d.y > 0 ? 1 : d.z > 0 ? 2 : d.x < 0 ? 3 : d.y < 0 ? 4 : 5));
            else
                ImGui::SetTooltip("View from %s%s%s (drag to orbit)", d.y > 0 ? "top " : d.y < 0 ? "bottom " : "",
                                  d.z > 0 ? "front " : d.z < 0 ? "back " : "", d.x > 0 ? "right" : d.x < 0 ? "left" : "");
        }
    }

    glm::vec2 ViewportPanel::ViewCubeCentre() const
    {
        using EditorTheme::Px;
        return {m_Max.x - Px(14.0f) - Px(ViewCubeHalf) * 1.9f, m_Min.y + Px(48.0f) + Px(ViewCubeHalf) * 1.9f};
    }

    void ViewportPanel::DrawStatsOverlay()
    {
        if (!m_ShowStats)
            return;
        const auto&    stats = m_Client->GetLastResult().Stats;
        const auto&    streaming = m_Client->GetLastResult().FrameStats.TextureStreaming;
        const ImGuiIO& io    = ImGui::GetIO();
        const float    height =
            (stats.AutoExposureEV ? 116.f : 96.f) + (m_Client->GetLastResult().SpriteStats.QuadCount ? 20.f : 0.f) +
            (streaming.BudgetBytes ? 40.f : 0.f) + 20.f * float(m_Client->GetLastResult().CameraMilliseconds.size());
        OverlayGroup({m_Min.x + EditorTheme::Px(10.0f), m_Max.y - EditorTheme::Px(height)}, [&] {
            ImGui::Text("%.0f FPS  %.2f ms", io.Framerate, io.Framerate > 0.0f ? 1000.0f / io.Framerate : 0.0f);
            ImGui::Text("%u x %u", m_Size.x, m_Size.y);
            for (const auto& [name, ms] : m_Client->GetLastResult().CameraMilliseconds)
                ImGui::Text("%s  %.2f ms CPU", name.c_str(), ms);
            const auto& sprites = m_Client->GetLastResult().SpriteStats;
            ImGui::Text("%u draw calls", stats.DrawCalls);
            if (sprites.QuadCount)
                ImGui::Text("%u sprite batches", sprites.DrawCalls);
            ImGui::Text("%llu triangles", static_cast<unsigned long long>(stats.Triangles));
            if (stats.AutoExposureEV)
                ImGui::Text("Auto EV100 %.2f", *stats.AutoExposureEV);
            if (streaming.BudgetBytes)
            {
                constexpr double mib = 1024. * 1024.;
                ImGui::Text("Texture pool %.1f / %.1f MiB",
                            double(streaming.ResidentBytes + streaming.PendingBytes + streaming.RetiringBytes) / mib,
                            double(streaming.BudgetBytes) / mib);
                ImGui::Text(
                    "%u pending uploads  %u evictions/s", streaming.PendingUploads, streaming.EvictionsPerSecond);
            }
        });
    }

    // ---------------------------------------------------------------------- gizmo and toolbar

    Gizmo::Settings ViewportPanel::ToolbarSettings() const
    {
        Gizmo::Settings settings;
        settings.Size          = EditorTheme::Px(m_GizmoSize);
        settings.PickRadius    = EditorTheme::Px(10.0f);
        settings.Snap          = m_GizmoSnap;
        settings.TranslateStep = m_SnapMove;
        settings.RotateStep    = m_SnapRotate;
        settings.ScaleStep     = m_SnapScale;
        return settings;
    }

    Gizmo::Settings ViewportPanel::GizmoSettings() const
    {
        auto settings = ToolbarSettings();
        if (Is2D())
        {
            settings.Planar        = true;
            settings.TranslateStep = 0;
        }
        return settings;
    }

    Gizmo::View ViewportPanel::GizmoView() const
    {
        auto view = Gizmo::View::From(m_Camera, {m_Min.x, m_Min.y}, {m_Max.x - m_Min.x, m_Max.y - m_Min.y});
        if (m_Client && m_Client->ShowPixels && m_Scene && !UsesSceneCamera() &&
            m_Scene->GetPicture().Mode != PictureMode::Window)
        {
            const auto  layout = LayoutPicture(m_Scene->GetPicture(), m_Size);
            const auto& eye    = m_Client->GetLastResult().View.Scene.sceneCamera;
            view.ViewMatrix    = eye.viewMatrix;
            view.Projection    = eye.camera.GetProjectionMatrix();
            view.Min += glm::vec2(layout.Offset) + m_Client->GetLastResult().PictureShift;
            view.Size = glm::vec2(layout.Extent);
        }
        return view;
    }

    void ViewportPanel::BeginHandles()
    {
        const ImGuiIO& io = ImGui::GetIO();
        Gizmo::Input   input;
        input.Mouse      = {io.MousePos.x, io.MousePos.y};
        input.Down       = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        input.Pressed    = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        input.Released   = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        input.Cancel     = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        input.InvertSnap = io.KeyCtrl;
        input.Alt        = io.KeyAlt;
        // Alt starts orbiting, so it only changes a drag already running (a box face's other side).
        input.Allowed = m_ImageHovered && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() && !io.KeyAlt &&
                        m_Navigation == Navigation::None && !m_ViewCube.IsPressed() &&
                        !ImGui::IsMouseHoveringRect(m_CubeMin, m_CubeMax, false) && !m_Modal.IsActive() &&
                        !m_Gizmo.IsDragging() && !m_MeshTool.GetGizmo().IsDragging() && !UsesSceneCamera() &&
                        !(Is2D() && m_Tool == Tool::Rectangle);
        m_Handles.Begin(GizmoView(), input, GizmoSettings());
        m_HandleInput         = input;
        m_HandlesWereDragging = m_Handles.IsDragging() || (m_VfxHandles && m_VfxHandles->IsDragging());
        m_VfxDeclared         = false;
    }

    void ViewportPanel::VfxHandles(Entity selected)
    {
        if (!m_VfxHandles || !selected || !selected.HasComponent<ParticleSystemComponent>() || UsesSceneCamera())
            return;
        const auto&             c = selected.GetComponent<ParticleSystemComponent>();
        VfxGizmos::Pointer      pointer {GizmoView(), m_HandleInput, GizmoSettings()};
        // ImGui's Shift and the axis keys choose a point handle's constraint as the drag starts.
        pointer.Input.Shift   = ImGui::GetIO().KeyShift;
        pointer.Input.AxisKey = ImGui::IsKeyDown(ImGuiKey_X) ? 0 : ImGui::IsKeyDown(ImGuiKey_Y) ? 1 : ImGui::IsKeyDown(ImGuiKey_Z) ? 2 : -1;
        m_HandleInput         = pointer.Input;
        m_VfxHandles->Declare(m_Handles, pointer, selected.GetUUID(), c.System, m_Scene->GetWorldTransform(selected));
        m_VfxDeclared = true;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(m_Min, m_Max, true);
        for (const auto& line : m_VfxHandles->GetGizmos().Lattice())
            OverlaySegment(draw, line.From, line.To, line.Color, 1.0f);
        draw->PopClipRect();
    }

    void ViewportPanel::EndVfxHandles(std::vector<GizmoDraw>& draws)
    {
        if (!m_VfxHandles)
            return;
        if (!m_VfxDeclared)
        {
            // Nothing declared this frame (deselected, playing): drop a drag of it.
            if (m_VfxHandles->IsDragging())
                m_VfxHandles->Reset();
            return;
        }
        m_VfxHandles->Update(m_Handles, {GizmoView(), m_HandleInput, GizmoSettings()});
        m_VfxHandles->GetGizmos().AppendDraws(draws);
        const auto& gizmos = m_VfxHandles->GetGizmos();
        DrawGizmoReadout(gizmos.Readout(), gizmos.ReadoutPosition());
        if (!gizmos.Message().empty() && gizmos.IsDragging())
            ImGui::SetTooltip("%s", gizmos.Message().c_str());
    }

    bool ViewportPanel::StartModal(Gizmo::Operation op, bool extrude)
    {
        Entity          selected = m_Hierarchy.GetSelected();
        if (!selected || m_Client->HiddenInEditor().count(selected.GetUUID()))
            return false;
        const auto      view     = GizmoView();
        const glm::vec2 mouse(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y);
        Gizmo::Pivot    pivot;
        glm::mat3       local(1.0f);
        if (m_MeshTool.IsEditing(selected))
        {
            const auto first = m_MeshTool.SelectionPivot(selected, EditView(), m_Orientation);
            const auto own   = m_MeshTool.SelectionPivot(selected, EditView(), Gizmo::Orientation::Local);
            if (!first || !own || !m_MeshTool.BeginTransform(selected, extrude))
                return false;
            pivot         = *first;
            local         = own->Axes;
            m_ModalTarget = ModalTarget::Mesh;
        }
        else
        {
            const auto targets = TransformSelection(m_Hierarchy, *m_Scene, *m_Client, Is2D());
            if (extrude || targets.empty())
                return false;
            pivot = Gizmo::SelectionPivot(*m_Scene, targets, selected, m_PivotMode, m_Orientation, view);
            local = Gizmo::ResolveAxes(Gizmo::Orientation::Local, m_Scene->GetWorldTransform(selected), view);
            m_GizmoTargets.Begin(*m_Scene, targets);
            if (Is2D())
                StartSnap(targets);
            m_ModalTarget = ModalTarget::Entities;
        }
        m_Gizmo.Reset();
        if (Is2D())
            local = pivot.Axes = Gizmo::ResolveAxes(Gizmo::Orientation::View, glm::mat4(1), view);
        m_Modal.Start(
            op, view, pivot, Is2D() ? Gizmo::Orientation::View : m_Orientation, local, GizmoSettings(), mouse);
        return true;
    }

    bool ViewportPanel::UpdateModal(std::vector<GizmoDraw>& draws)
    {
        const ImGuiIO& io       = ImGui::GetIO();
        Entity         selected = m_Hierarchy.GetSelected();
        const bool     editing  = m_MeshTool.IsEditing(selected);
        if (!m_Modal.IsActive())
        {
            // Under the pointer, unless another view (the Ragdoll editor's) has the keyboard.
            const bool ready = selected && m_ImageHovered && !Widgets::ViewKeysTakenElsewhere() && !UsesSceneCamera() &&
                               !IsPaintingCloth() && !io.WantTextInput &&
                               !io.KeyCtrl && !io.KeyAlt && m_Navigation == Navigation::None && !ImGui::IsAnyItemActive() &&
                               !m_Gizmo.IsDragging() && !m_MeshTool.GetGizmo().IsDragging() && !m_Handles.IsDragging() &&
                               !ImGui::IsMouseDown(ImGuiMouseButton_Left);
            if (!ready)
                return false;
            const auto mode    = m_MeshTool.GetMode();
            bool       started = false;
            if (ImGui::IsKeyPressed(ImGuiKey_G, false))
                started = StartModal(Gizmo::Operation::Translate, false);
            else if (!m_RPicksScaleTool && ImGui::IsKeyPressed(ImGuiKey_R, false))
                started = StartModal(Gizmo::Operation::Rotate, false);
            else if (ImGui::IsKeyPressed(ImGuiKey_S, false))
                started = StartModal(Gizmo::Operation::Scale, false);
            else if (editing && (mode == MeshEditTool::Mode::Face || mode == MeshEditTool::Mode::Edge) &&
                     ImGui::IsKeyPressed(ImGuiKey_E, false))
                started = StartModal(Gizmo::Operation::Translate, true); // Extrude, then move.
            if (!started)
                return false;
            m_ModalThisFrame = true;
            m_Modal.AppendDraws(draws);
            return true;
        }
        m_ModalThisFrame = true;
        // The selection or the editor view went away: put things back.
        const bool  lost  = !selected || m_Client->HiddenInEditor().count(selected.GetUUID()) || UsesSceneCamera() ||
                            (m_ModalTarget == ModalTarget::Entities && !m_GizmoTargets.IsActive()) ||
                            (m_ModalTarget == ModalTarget::Mesh && !editing);
        const auto input = Widgets::ModalTransformInput(lost);
        const auto  event = m_Modal.Update(GizmoView(), input);
        const auto& delta = m_Modal.GetDelta();
        switch (event)
        {
            case Gizmo::Event::Dragged:
            case Gizmo::Event::Committed:
                if (m_ModalTarget == ModalTarget::Entities)
                    ApplyTransform(delta);
                else if (m_ModalTarget == ModalTarget::Mesh)
                    m_MeshTool.ApplyDelta(selected, EditView(), delta);
                if (event == Gizmo::Event::Committed)
                {
                    // One undo step: the editor records once the keys and buttons are up.
                    m_GizmoTargets.Clear();
                    if (m_ModalTarget == ModalTarget::Mesh)
                        m_MeshTool.EndTransform(selected, true);
                }
                break;
            case Gizmo::Event::Cancelled:
                if (m_ModalTarget == ModalTarget::Entities && m_GizmoTargets.IsActive())
                    m_GizmoTargets.Restore();
                m_GizmoTargets.Clear();
                if (m_ModalTarget == ModalTarget::Mesh)
                    m_MeshTool.EndTransform(selected, false);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                    m_SwallowRightClick = true;
                break;
            default:
                break;
        }
        if (!m_Modal.IsActive())
            m_ModalTarget = ModalTarget::None;
        m_Modal.AppendDraws(draws);
        return true;
    }

    void ViewportPanel::DrawModalStatus()
    {
        // The status line along the bottom of the view, like Blender's header text.
        Widgets::DrawModalTransformStatus(m_Modal, {m_Min.x + EditorTheme::Px(10.0f), m_Max.y - EditorTheme::Px(10.0f)},
                                          EditorTheme::Px(1.0f));
    }

    Gizmo::Plane ViewportPanel::Plane() const
    {
        return {KansFileSystem::Sorting().PlaneXZ,
                m_Client ? &m_Client->GetLastResult().View.Scene.sceneCamera : nullptr};
    }

    float ViewportPanel::SnapStep() const
    {
        return m_SnapPlane.Step(m_SnapMove, KansFileSystem::Sorting().PixelsPerUnit);
    }

    float ViewportPanel::GuideTolerance() const
    {
        return m_SnapPlane.Neighbours ? EditorTheme::Px(5) * GizmoView().UnitsPerPixel(m_Camera.GetFocus()) : 0;
    }

    void ViewportPanel::StartSnap(const std::vector<Entity>& targets)
    {
        m_SnapIndex.Guide[0].reset();
        m_SnapIndex.Guide[1].reset();
        m_StartFrame = Gizmo::SelectionFrame(*m_Scene, targets, Plane());
        m_MoveAxes   = {m_Gizmo.GetActive() != Gizmo::Handle::Y, m_Gizmo.GetActive() != Gizmo::Handle::X};
        if (m_SnapPlane.Neighbours)
            m_SnapIndex.Build(*m_Scene, targets, Plane(), m_Client->HiddenInEditor());
    }

    void ViewportPanel::DrawGuides()
    {
        for (int axis = 0; axis < 2; ++axis)
            if (auto line = m_SnapIndex.Guide[axis])
            {
                glm::vec2 p(0);
                p[axis] = *line;
                auto at = GizmoView().ToScreen(Plane().World(p));
                if (!at)
                    continue;
                ImVec2 a = m_Min, b = m_Max;
                if (axis == 0)
                    a.x = b.x = at->x;
                else
                    a.y = b.y = at->y;
                ImGui::GetWindowDrawList()->AddLine(a, b, IM_COL32(250, 93, 200, 240));
            }
    }

    void ViewportPanel::ApplyTransform(Gizmo::Delta delta)
    {
        if (Is2D())
        {
            const auto plane = Plane();
            if (delta.Op == Gizmo::Operation::Translate)
            {
                auto       d     = plane.Project(delta.Translation);
                const bool modal = m_ModalTarget == ModalTarget::Entities;
                if (d != glm::vec2(0) && m_GizmoSnap != ImGui::GetIO().KeyCtrl && !(modal && m_Modal.IsNumeric()))
                {
                    const auto& constraint = m_Modal.GetConstraint();
                    auto        axes       = m_MoveAxes;
                    if (modal && !constraint.IsFree() && !constraint.Plane)
                        axes = {constraint.Axis == 0, constraint.Axis == 1};
                    d = m_SnapIndex.Move(m_StartFrame, d, SnapStep(), GuideTolerance(), axes);
                    DrawGuides();
                }
                delta.Translation = plane.World(d);
            }
            if (delta.Op == Gizmo::Operation::Scale)
                delta.Scale.z = 1;
        }
        m_GizmoTargets.Apply(delta, Is2D());
    }

    void ViewportPanel::DrawRectangle(bool allowed)
    {
        const auto&       io      = ImGui::GetIO();
        const auto        view    = GizmoView();
        const auto        plane   = Plane();
        auto              targets = TransformSelection(m_Hierarchy, *m_Scene, *m_Client, Is2D());
        std::vector<UUID> ids;
        for (Entity e : targets)
            ids.push_back(e.GetUUID());
        if (ids != m_RectSelection)
        {
            m_Rect.End(true);
            m_RectSelection = ids;
            m_RectPivot.reset();
        }
        if (targets.empty())
            return;
        auto       frame     = Gizmo::SelectionFrame(*m_Scene, targets, plane);
        const bool temporary = targets.size() > 1 || !targets.front().HasComponent<SpriteRendererComponent>();
        if (temporary && m_RectPivot)
            frame.Pivot += frame.Axes * *m_RectPivot;
        const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
        auto            point  = plane.Project(view.RayAt(mouse).Origin);
        const float     radius = EditorTheme::Px(6);
        const auto      hit    = Gizmo::HitRect(frame, point, radius * view.UnitsPerPixel(plane.World(point)));
        bool            busy   = m_Rect.Active();
        if (!busy && allowed && hit.Action != Gizmo::RectAction::None &&
            (!io.KeyAlt || hit.Action == Gizmo::RectAction::Resize))
        {
            ImGui::SetMouseCursor(hit.Action == Gizmo::RectAction::Move ?
                                      ImGuiMouseCursor_ResizeAll :
                                  hit.Action == Gizmo::RectAction::Resize ?
                                      (hit.Handle.x == 0               ? ImGuiMouseCursor_ResizeNS :
                                       hit.Handle.y == 0               ? ImGuiMouseCursor_ResizeEW :
                                       hit.Handle.x * hit.Handle.y < 0 ? ImGuiMouseCursor_ResizeNWSE :
                                                                         ImGuiMouseCursor_ResizeNESW) :
                                      ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(0))
            {
                StartSnap(targets);
                m_Rect.Begin(*m_Scene, targets, plane, frame, hit, point);
            }
        }
        m_RectOwnsPointer = m_Rect.Active();
        if (busy)
        {
            const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(1);
            if (!cancel && io.MouseDragMaxDistanceSqr[0] > 0)
            {
                bool snap  = m_GizmoSnap != io.KeyCtrl;
                auto label = m_Rect.Update(point,
                                           io.KeyShift,
                                           io.KeyAlt,
                                           snap ? &m_SnapIndex : nullptr,
                                           SnapStep(),
                                           GuideTolerance(),
                                           m_SnapRotate);
                if (snap)
                    DrawGuides();
                DrawGizmoReadout(label, mouse + glm::vec2(EditorTheme::Px(14)));
            }
            if (cancel || !ImGui::IsMouseDown(0))
            {
                m_Rect.End(cancel);
                m_SwallowRightClick = cancel;
            }
            frame = Gizmo::SelectionFrame(*m_Scene, targets, plane);
            if (temporary && glm::determinant(frame.Axes) != 0)
            {
                m_RectPivot = glm::inverse(frame.Axes) * (m_Rect.PivotPosition() - frame.Pivot);
                frame.Pivot = m_Rect.PivotPosition();
            }
        }
        auto draw   = ImGui::GetWindowDrawList();
        auto screen = [&](glm::vec2 p) {
            auto s = view.ToScreen(plane.World(p)).value_or(view.Min);
            return ImVec2(s.x, s.y);
        };
        constexpr auto color = IM_COL32(65, 196, 255, 255);
        for (int i = 0; i < 8; i += 2)
            draw->AddLine(screen(frame.At(Gizmo::RectHandles[i])),
                          screen(frame.At(Gizmo::RectHandles[(i + 2) % 8])),
                          color,
                          1.5f);
        float size = radius * .67f;
        for (auto handle : Gizmo::RectHandles)
        {
            ImVec2 p = screen(frame.At(handle));
            draw->AddRectFilled({p.x - size, p.y - size}, {p.x + size, p.y + size}, IM_COL32_WHITE);
            draw->AddRect({p.x - size, p.y - size}, {p.x + size, p.y + size}, color);
        }
        draw->AddCircle(screen(frame.Pivot), radius, IM_COL32(20, 24, 30, 200), 0, 4);
        draw->AddCircle(screen(frame.Pivot), radius, IM_COL32(255, 204, 65, 255), 0, 2);
    }

#include "Panels/Tiles/ViewportTiles.inl"
    void ViewportPanel::DrawGizmo()
    {
        m_SwallowRightClick = false;
        // A right click that cancelled a handle drag does not start looking around either.
        if (m_HandlesWereDragging && !m_Handles.IsDragging() && !(m_VfxHandles && m_VfxHandles->IsDragging()) &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            m_SwallowRightClick = true;
        std::vector<GizmoDraw> draws;
        const bool             modal    = UpdateModal(draws);
        Entity                 selected = m_Hierarchy.GetSelected();
        auto& palette = CurrentPalette();
        if (!modal && !m_Playing && Is2D() && !UsesSceneCamera() && !IsPaintingCloth() && palette.Active(selected) &&
            !m_Client->HiddenInEditor().count(selected.GetUUID()) &&
            !m_Client->GetLastResult().View.HidesPart(selected.GetUUID(), SortPart::Tile))
        {
            DrawTiles(selected);
            m_TileDrag = palette.Dragging;
            m_Client->SetGizmo(std::move(draws));
            return;
        }
        m_TileDrag = palette.Dragging = false;
        // While a modal transform runs the gizmo hides, as in Blender.
        const bool shown       = !modal && selected && !m_Client->HiddenInEditor().count(selected.GetUUID()) &&
                                 (!m_Gizmo.IsDragging() || m_GizmoTargets.IsActive()) && m_Tool != Tool::Select &&
                                 m_Tool != Tool::Rectangle && !UsesSceneCamera() && !IsPaintingCloth();
        m_RectOwnsPointer      = false;
        const bool rectangular = Is2D() && m_Tool == Tool::Rectangle && !UsesSceneCamera() && !modal &&
                                 !IsPaintingCloth() && selected &&
                                 !m_Client->HiddenInEditor().count(selected.GetUUID());
        if (rectangular)
            DrawRectangle(m_ImageHovered && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() &&
                          m_Navigation == Navigation::None);
        else if (m_Rect.Active())
            m_Rect.End(true);
        if (!shown)
        {
            // The selection went away (or the tool changed) mid-drag: put things back.
            if (!modal)
            {
                if (m_Gizmo.IsDragging() && m_GizmoTargets.IsActive())
                    m_GizmoTargets.Restore();
                m_GizmoTargets.Clear();
            }
            m_Gizmo.Reset();
            m_Handles.End();
            EndVfxHandles(draws);
            m_Handles.AppendDraws(draws);
            m_Client->SetGizmo(std::move(draws));
            DrawModalStatus();
            return;
        }
        const ImGuiIO& io = ImGui::GetIO();
        Gizmo::Input   input;
        input.Mouse      = {io.MousePos.x, io.MousePos.y};
        input.Down       = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        input.Pressed    = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        input.Released   = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        input.Cancel     = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        input.InvertSnap = io.KeyCtrl;
        // A toolbar control, the view cube or navigation has the pointer; a handle being
        // dragged, or winning the hover, too (resolved below).
        input.Allowed = m_ImageHovered && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive() && !io.KeyAlt &&
                        m_Navigation == Navigation::None && !m_ViewCube.IsPressed() &&
                        !ImGui::IsMouseHoveringRect(m_CubeMin, m_CubeMax, false);
        const bool dragging = IsGizmoDragging();
        const auto mode     = m_Tool == Tool::Rotate    ? Gizmo::Mode::Rotate :
                              m_Tool == Tool::Scale     ? Gizmo::Mode::Scale :
                              m_Tool == Tool::Transform ? Gizmo::Mode::Combined :
                                                          Gizmo::Mode::Translate;
        const auto settings = GizmoSettings();
        const auto view     = GizmoView();
        const Gizmo::TransformGizmo* gizmo = &m_Gizmo;
        if (m_MeshTool.IsEditing(selected))
        {
            m_Handles.End();
            EndVfxHandles(draws);
            input.Allowed = input.Allowed && !m_Handles.IsDragging();
            // In element modes the gizmo moves the selected vertices, edges or faces.
            m_MeshTool.Manipulate(selected,
                                  EditView(),
                                  mode,
                                  Is2D() ? Gizmo::Orientation::View : m_Orientation,
                                  settings,
                                  input,
                                  io.KeyShift);
            m_MeshTool.AppendGizmoDraws(draws);
            gizmo = &m_MeshTool.GetGizmo();
        }
        else
        {
            // Entities scale along their own axes, so the scale handles follow the active entity.
            const auto orientation = Is2D()                     ? Gizmo::Orientation::View :
                                     mode == Gizmo::Mode::Scale ? Gizmo::Orientation::Local :
                                                                  m_Orientation;
            const auto targets     = TransformSelection(m_Hierarchy, *m_Scene, *m_Client, Is2D());
            const auto pivot       = Gizmo::SelectionPivot(*m_Scene, targets, selected, m_PivotMode, orientation, view);
            // The gizmo takes part in the handles' hover resolution: one of them is hot.
            if (!m_Gizmo.IsDragging() && input.Allowed)
            {
                const auto hit = m_Gizmo.Pick(view, pivot, mode, settings, input.Mouse);
                if (hit.Id != Gizmo::Handle::None)
                    m_Handles.Offer(GizmoHandleId, hit.Depth, hit.Distance, Gizmo::HandlePriority(hit.Id));
            }
            m_Handles.End();
            EndVfxHandles(draws);
            if (!m_Gizmo.IsDragging())
                input.Allowed = input.Allowed && !m_Handles.IsDragging() && !(m_VfxHandles && m_VfxHandles->IsDragging()) &&
                                (m_Handles.Hot() == 0 || m_Handles.Hot() == GizmoHandleId);
            switch (m_Gizmo.Update(view, pivot, mode, settings, input))
            {
                case Gizmo::Event::Began:
                    m_GizmoTargets.Begin(*m_Scene, targets);
                    if (Is2D())
                        StartSnap(targets);
                    break;
                case Gizmo::Event::Dragged:
                    if (!Is2D() || io.MouseDragMaxDistanceSqr[0] > 0)
                        ApplyTransform(m_Gizmo.GetDelta());
                    break;
                case Gizmo::Event::Committed:
                    // The editor records the step once the button is up (EditorLayer::TrackSceneEdits).
                    if (!Is2D() || io.MouseDragMaxDistanceSqr[0] > 0)
                        ApplyTransform(m_Gizmo.GetDelta());
                    m_GizmoTargets.Clear();
                    break;
                case Gizmo::Event::Cancelled:
                    m_GizmoTargets.Restore();
                    m_GizmoTargets.Clear();
                    break;
                case Gizmo::Event::None:
                    break;
            }
            m_Gizmo.AppendDraws(draws);
        }
        m_Handles.AppendDraws(draws);
        if (dragging && !IsGizmoDragging() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            m_SwallowRightClick = true;
        m_Client->SetGizmo(std::move(draws));
        DrawGizmoReadout(gizmo->Readout(), gizmo->ReadoutPosition());
    }

    void ViewportPanel::DrawGizmoReadout(const std::string& text, glm::vec2 at)
    {
        if (text.empty())
            return;
        using EditorTheme::Px;
        ImDrawList*  draw = ImGui::GetWindowDrawList();
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        const ImVec2 pad {Px(6.0f), Px(3.0f)};
        draw->AddRectFilled({at.x, at.y}, {at.x + size.x + pad.x * 2, at.y + size.y + pad.y * 2}, IM_COL32(18, 18, 22, 215),
                            Px(4.0f));
        draw->AddText({at.x + pad.x, at.y + pad.y}, IM_COL32(240, 240, 240, 255), text.c_str());
    }

    void ViewportPanel::DrawToolbar()
    {
        using EditorTheme::Px;
        using EditorMenus::ViewportMenu;
        const float top  = m_Min.y + Px(8.0f);
        const float left = m_Min.x + Px(10.0f);
        // The right-hand group starts where last frame's width puts it. The groups collapse to fit:
        // first tight (icons only, closer together; View Mode and Show lose their labels), then the
        // element modes and the secondary-motion preview move into an overflow menu.
        // Each level with its own right-hand width, so the layout does not flip between frames.
        const auto rightStartAt = [&](int at) { return m_Max.x - Px(10.0f) - m_RightToolbarWidths[at >= 1 ? 1 : 0]; };
        int        level        = 0;
        while (level < 2 && m_ToolbarWidths[level] > rightStartAt(level) - Px(6.0f) - left)
            ++level;
        const float rightStart = rightStartAt(level);
        const bool  tight      = level >= 1;
        const float gap   = tight ? Px(3.0f) : Px(6.0f);
        // A dropdown's button: opens its popup on a click, or when a test or shortcut asked for it.
        const auto opens = [&](bool clicked, ViewportMenu menu, const char* id) {
            // Under its button, whatever the pointer's position; on the right half aligned to the button's
            // right edge, so it stays inside the view.
            const bool   rightHalf = ImGui::GetItemRectMax().x > (m_Min.x + m_Max.x) * 0.5f;
            const ImVec2 below     = {rightHalf ? ImGui::GetItemRectMax().x : ImGui::GetItemRectMin().x,
                                      ImGui::GetItemRectMax().y + Px(4.0f)};
            if (clicked || m_RequestedMenu == menu)
            {
                ImGui::SetNextWindowPos(below, ImGuiCond_Always, {rightHalf ? 1.0f : 0.0f, 0.0f});
                ImGui::OpenPopup(id);
                m_RequestedMenu.reset();
            }
            DrawMenuPopup(menu, id);
        };

        // 1. Transform and Snapping: transform tools; space, pivot, snapping and the Transform menu.
        float x =
            OverlayGroup({left, top},
                         [&] {
                             const struct
                             {
                                 Tool        Type;
                                 const char *Id, *Icon, *Tooltip;
                             } tools[] = {
                                 {Tool::Select, "##SelectTool", ICON_FA_POINTER, "Select (Q)"},
                                 {Tool::Move,
                                  "##MoveTool",
                                  ICON_FA_ARROWS_MOVE,
                                  "Move (W; G over the view moves from the pointer)"},
                                 {Tool::Rotate,
                                  "##RotateTool",
                                  ICON_FA_ROTATE,
                                  "Rotate (E; R over the view rotates from the pointer)"},
                                 {Tool::Scale,
                                  "##ScaleTool",
                                  ICON_FA_SCALE,
                                  "Scale (R away from the view; S over it scales from the pointer)"},
                                 {Tool::Transform, "##TransformTool", ICON_FA_EXPAND, "Move, rotate and scale (Y)"},
                                 {Tool::Rectangle,
                                  "##RectangleTool",
                                  ICON_FA_VECTOR_SQUARE,
                                  "Rectangle (T)  Shift keeps ratio, Alt resizes from center"},
                             };
                             for (const auto& [type, id, icon, tooltip] : tools)
                             {
                                 if (type == Tool::Rectangle && !Is2D())
                                     continue;
                                 if (type != Tool::Select)
                                     ImGui::SameLine();
                                 if (ToolButton(id, icon, tooltip, m_Tool == type, !IsGizmoDragging()))
                                     m_Tool = type;
                             }
                             ImGui::SameLine();
                             if (ToolButton("##Planar",
                                            "2D",
                                            "2D view (F6)",
                                            Is2D(),
                                            !IsGizmoDragging() && !UsesSceneCamera() && !m_Playing))
                                 Set2D(!Is2D());
                         }) +
            gap;
        x = OverlayGroup(
                {x, top},
                [&] {
                    if (Is2D())
                    {
                        if (ToolButton("##UnlitSprites", ICON_FA_SUN, "Show sprites unlit", m_UnlitSprites))
                            m_UnlitSprites = !m_UnlitSprites;
                    }
                    else
                    {
                        // Orientation: local, world, view (each click moves to the next).
                        const auto  orientation = m_Orientation;
                        const char* icon        = orientation == Gizmo::Orientation::Local ? ICON_FA_CUBE :
                                                  orientation == Gizmo::Orientation::World ? ICON_FA_GLOBE :
                                                                                             ICON_FA_VIDEO;
                        const char* label       = orientation == Gizmo::Orientation::Local ? "Local" :
                                                  orientation == Gizmo::Orientation::World ? "World" :
                                                                                             "View";
                        const char* tip = orientation == Gizmo::Orientation::Local ? "Local axes (click for world)" :
                                          orientation == Gizmo::Orientation::World ? "World axes (click for view)" :
                                                                                     "View axes (click for local)";
                        const bool  clicked =
                            tight ? ToolButton("##Orientation", icon, tip) : Widgets::TextButton(icon, label, tip);
                        if (clicked && !IsGizmoDragging())
                            m_Orientation = orientation == Gizmo::Orientation::Local ? Gizmo::Orientation::World :
                                            orientation == Gizmo::Orientation::World ? Gizmo::Orientation::View :
                                                                                       Gizmo::Orientation::Local;
                    }
                    ImGui::SameLine();
                    const bool median = m_PivotMode == Gizmo::PivotMode::Median;
                    if (ToolButton("##Pivot",
                                   median ? ICON_FA_CIRCLE_DOT : ICON_FA_THUMBTACK,
                                   median ? "Pivot: the selection's median point (click for the active entity)" :
                                            "Pivot: the active entity (click for the median point)",
                                   false,
                                   !IsGizmoDragging()))
                        m_PivotMode = median ? Gizmo::PivotMode::Active : Gizmo::PivotMode::Median;
                    ImGui::SameLine();
                    if (ToolButton("##Snap", ICON_FA_MAGNET, "Snap (or hold Ctrl while dragging)", m_GizmoSnap))
                        m_GizmoSnap = !m_GizmoSnap;
                    ImGui::SameLine();
                    float*      snapStep = m_Tool == Tool::Rotate ? &m_SnapRotate :
                                           m_Tool == Tool::Scale  ? &m_SnapScale :
                                                                    &m_SnapMove;
                    const char* format   = m_Tool == Tool::Rotate ? "%.0f°" : "%.2f";
                    ImGui::SetNextItemWidth(tight ? Px(48.0f) : Px(64.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                        {tight ? Px(4.0f) : Px(6.0f), (Px(26.0f) - ImGui::GetFontSize()) * 0.5f});
                    ImGui::DragFloat("##snap", snapStep, 0.05f, 0.01f, 360.0f, format);
                    ImGui::PopStyleVar();
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Snap step for the current tool");
                    ImGui::SameLine();
                    opens(ToolButton(
                              "##TransformMenu", ICON_FA_CARET_DOWN, "Transform: gizmo options and transform tools"),
                          ViewportMenu::Transform,
                          "##ViewportTransform");
                }) +
            gap;
        // Secondary motion: spring bones and cloth run on the edit scene's animated pose.
        const auto motion = [&] {
            const bool previewing = m_Scene->IsSecondaryMotionPreviewEnabled();
            if (ToolButton("##MotionPreview",
                           ICON_FA_WIND,
                           previewing ? "Preview secondary motion (on): springs and cloth follow the animated pose" :
                                        "Preview secondary motion: run springs and cloth on the edit scene",
                           previewing,
                           !m_Playing))
                SecondaryMotionEditing::SetPreview(*m_Scene, !previewing);
            ImGui::SameLine();
            if (ToolButton("##MotionReset",
                           ICON_FA_ROTATE_LEFT,
                           "Reset the secondary-motion preview",
                           false,
                           previewing && !m_Playing))
                m_Scene->ResetSecondaryMotion();
        };
        float leftEnd = x;
        if (level < 2)
        {
            x       = OverlayGroup({x, top}, [&] { m_MeshTool.DrawModeButtons(m_Hierarchy.GetSelected()); }) + gap;
            leftEnd = OverlayGroup({x, top}, motion);
        }
        else
            leftEnd = OverlayGroup({x, top}, [&] {
                if (ToolButton("##ToolbarMore",
                               ICON_FA_ELLIPSIS_VERTICAL,
                               "More: element modes and the secondary-motion preview"))
                    ImGui::OpenPopup("##ViewportMore");
                if (ImGui::BeginPopup("##ViewportMore"))
                {
                    m_MeshTool.DrawModeButtons(m_Hierarchy.GetSelected());
                    motion();
                    ImGui::EndPopup();
                }
            });
        m_ToolbarWidths[level] = leftEnd - left;
        m_ToolbarLayout        = {leftEnd, rightStart, level};
        if (!UsesSceneCamera())
        {
            if (IsPaintingCloth())
                m_ClothPaint.DrawPanel({m_Min.x + Px(10.0f), m_Min.y + Px(48.0f)},
                                       ClothPaintTool::View {m_Min, m_Max, &m_Camera, m_Scene.get()});
            else
                m_MeshTool.DrawPanel(m_Hierarchy.GetSelected(), {m_Min.x + Px(10.0f), m_Min.y + Px(48.0f)});
        }

        // 2-5. Camera, View Mode and Show, Performance and Scalability, Viewport Options. Right-aligned
        // with last frame's width, since the labels change.
        const float right = m_Max.x - Px(10.0f);
        const float start = right - m_RightToolbarWidths[tight ? 1 : 0];
        const float end   = OverlayGroup({start, top}, [&] {
            // Entities hidden in this view (the Hierarchy's eye column); Play and the game view
            // show everything, so the button goes away there.
            const auto* visibility = m_Hierarchy.GetVisibility();
            if (visibility && !visibility->Hidden().empty() && !m_Client->HiddenInEditor().empty())
            {
                const std::string count = std::to_string(visibility->Hidden().size()) + " hidden";
                if (Widgets::TextButton(ICON_FA_EYE_SLASH,
                                        count.c_str(),
                                        "Entities hidden in the editor view; click to show all (Alt+H)",
                                        true))
                    m_Hierarchy.ShowAll();
                ImGui::SameLine();
            }
            const char* view       = m_Camera.IsOrthographic() ? m_ViewName : "Perspective";
            const char* cameraIcon = m_Camera.IsOrthographic() ? ICON_FA_VECTOR_SQUARE : ICON_FA_VIDEO;
            opens(tight ? ToolButton("##CameraOptions", cameraIcon, "Camera Options") :
                          Widgets::TextButton(cameraIcon, view, "Camera Options", false, true),
                  ViewportMenu::Camera,
                  "##ViewportCamera");
            ImGui::SameLine();
            const char* modeNames[] = {"Lit", "Base color", "Normals", "Wireframe", "Cascades", "Ray traced instances", "Reflection probe weights", "Indirect diffuse", "Ray traced shadow mask", "Path traced (reference)"};
            const char* mode        = modeNames[std::clamp(int(m_ViewMode), 0, 9)];
            opens(tight ? ToolButton("##ViewMode", ICON_FA_SUN, "View Mode") :
                          Widgets::TextButton(ICON_FA_SUN, mode, "View Mode", false, true),
                  ViewportMenu::ViewMode,
                  "##ViewportViewMode");
            ImGui::SameLine();
            opens(tight ? ToolButton("##Show", ICON_FA_EYE, "Show") :
                          Widgets::TextButton(ICON_FA_EYE, "Show", "Show flags", false, true),
                  ViewportMenu::Show,
                  "##ViewportShow");
            ImGui::SameLine();
            opens(ToolButton("##Performance", ICON_FA_GAUGE_HIGH, "Performance and Scalability", m_ShowStats),
                  ViewportMenu::Performance,
                  "##ViewportPerformance");
            ImGui::SameLine();
            opens(ToolButton("##ViewportOptions", ICON_FA_BARS, "Viewport Options"),
                  ViewportMenu::Options,
                  "##ViewportOptions");
        });
        m_RightToolbarWidths[tight ? 1 : 0] = end - start;
        if (m_ViewMode == SceneViewMode::PathTraced && m_Client)
        {
            OverlayGroup({left, top + Px(40.f)}, [&] {
                auto& cfg = m_Client->PathTracer;
                if (ToolButton("##PathOptions",
                               ICON_FA_GEAR,
                               m_Client->PathBeamWarning() ?
                                   "Path tracer settings\nSpot light beams without fog are omitted from path tracing." :
                                   "Path tracer settings"))
                    ImGui::OpenPopup("Reference settings");
                ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + Px(8.f)});
                ImGui::SetNextWindowSize({Px(340.f), 0.f});
                if (ImGui::BeginPopup("Reference settings"))
                {
                    PropertyGrid::Begin("PathTracer", 160.f);
                    const auto integer = [](const char* label, uint32_t& value, uint32_t lower, uint32_t upper,
                                            const char* tooltip = nullptr) {
                        if (!PropertyGrid::Row(label, tooltip))
                            return;
                        ImGui::PushID(label);
                        ImGui::DragScalar("##value", ImGuiDataType_U32, &value, 1.f, &lower, &upper, "%u",
                                          ImGuiSliderFlags_AlwaysClamp);
                        ImGui::PopID();
                    };
                    integer("Max samples", cfg.MaxSamples, 0, 1000000, "0 = unlimited");
                    integer("Samples per frame", cfg.SamplesPerFrame, 1, 64);
                    integer("Max bounces", cfg.MaxBounces, 0, 64);
                    if (PropertyGrid::Float("Firefly clamp", cfg.FireflyClamp, .1f, 0.f, 10000.f,
                                            cfg.FireflyClamp > 0 ? "%.1f (biased)" : "Off"))
                        cfg.FireflyClamp = std::clamp(cfg.FireflyClamp, 0.f, 10000.f);
                    bool environment = cfg.Environment != 0;
                    if (PropertyGrid::Checkbox("Environment", environment))
                        cfg.Environment = environment;
                    PropertyGrid::End();
                    ImGui::Separator();
                    if (Widgets::TextButton(ICON_FA_ROTATE_RIGHT, "Restart", "Restart accumulation"))
                        ++cfg.Restart;
                    ImGui::EndPopup();
                }
                const double seconds = m_Client->PathSeconds();
                const auto   count   = m_Client->PathSamples();
                ImGui::SameLine();
                ImGui::Text("samples %u / %s   %.1f/s   %.1fs%s",
                            count,
                            cfg.MaxSamples ? std::to_string(cfg.MaxSamples).c_str() : "unlimited",
                            seconds > 0 ? count / seconds : 0.,
                            seconds,
                            cfg.FireflyClamp > 0 ? "  biased" : "");
            });
        }
    }

    void ViewportPanel::DrawMenuPopup(EditorMenus::ViewportMenu menu, const char* id)
    {
        if (!ImGui::BeginPopup(id))
            return;
        Widgets::PushMenuStyle();
        if (Is2D() && !UsesSceneCamera() && menu == EditorMenus::ViewportMenu::Transform)
        {
            if (ImGui::MenuItem("Rectangle", "T", m_Tool == Tool::Rectangle))
                m_Tool = Tool::Rectangle;
            ImGui::SeparatorText("Sorting layer");
            auto selected = m_Hierarchy.GetSelected();
            if (ImGui::MenuItem("Move forward", "]", false, selected && !m_Playing))
                OrderSelection(Gizmo::OrderChange::Forward);
            if (ImGui::MenuItem("Move back", "[", false, selected && !m_Playing))
                OrderSelection(Gizmo::OrderChange::Backward);
            if (ImGui::MenuItem("Bring to front", "Shift+]", false, selected && !m_Playing))
                OrderSelection(Gizmo::OrderChange::Front);
            if (ImGui::MenuItem("Send to back", "Shift+[", false, selected && !m_Playing))
                OrderSelection(Gizmo::OrderChange::Back);
            if (ImGui::MenuItem("Isolate layer", nullptr, bool(m_IsolatedLayer), selected || m_IsolatedLayer))
                IsolateLayer(m_IsolatedLayer ? std::nullopt :
                                               std::optional<uint32_t>(Gizmo::OuterLayer(*m_Scene, selected)));
            ImGui::SeparatorText("2D snapping");
            ImGui::MenuItem("Grid in pixels", nullptr, &m_SnapPlane.PixelCells);
            ImGui::MenuItem("Snap to grid", nullptr, &m_SnapPlane.Grid);
            ImGui::MenuItem("Snap to pixels", nullptr, &m_SnapPlane.Pixels);
            ImGui::MenuItem("Edges and pivots", nullptr, &m_SnapPlane.Neighbours);
            ImGui::MenuItem("Enclose to select", nullptr, &m_SnapPlane.Enclose);
        }
        if (m_Client && menu == EditorMenus::ViewportMenu::ViewMode)
        {
            if (ImGui::MenuItem("Layers", nullptr, &m_Client->LayerColours))
                m_Client->SortingColours = false;
            if (ImGui::MenuItem("Sorting", nullptr, &m_Client->SortingColours))
                m_Client->LayerColours = false;
        }
        if (m_Client && menu == EditorMenus::ViewportMenu::Show && ImGui::BeginMenu("Render layers"))
        {
            const auto& layers = KansFileSystem::RenderLayers();
            for (unsigned slot : layers.Order)
                if (!layers.Names[slot].empty())
                    ImGui::CheckboxFlags(layers.Names[slot].c_str(), &m_Client->VisibleRenderLayers, 1u << slot);
            ImGui::EndMenu();
        }
        if (m_Client && m_Scene && menu == EditorMenus::ViewportMenu::Camera && ImGui::BeginMenu("Game view"))
        {
            if (!m_GameView)
                ImGui::MenuItem("Show pixels", nullptr, &m_Client->ShowPixels);
            if (ImGui::MenuItem("Whole picture", nullptr, !m_Client->SoloCamera))
                m_Client->SoloCamera = 0;
            for (const auto& pass : m_Scene->GetRenderWorld().Cameras())
            {
                ImGui::PushID(std::to_string(uint64_t(pass.EntityID)).c_str());
                if (ImGui::MenuItem(pass.Name.c_str(), nullptr, pass.EntityID == m_Client->SoloCamera))
                    m_Client->SoloCamera = pass.EntityID;
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
        const auto& layout = EditorMenus::Viewport(menu);
        EditorMenus::DrawSections(layout.Sections, [this](const EditorMenus::Entry& entry) { DrawMenuEntry(entry); });
        Widgets::PopMenuStyle();
        ImGui::EndPopup();
    }

    void ViewportPanel::DrawMenuEntry(const EditorMenus::Entry& entry)
    {
        using EditorTheme::Px;
        using EditorMenus::DrawItem;
        using EditorMenus::Item;
        const auto toggle = [&](bool& value) {
            if (DrawItem(entry, value))
                value = !value;
        };
        // A slider or field in a menu row: the label on the left, the control after it.
        const auto row = [&](const char* id, float width) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(entry.Label);
            ImGui::SameLine(Px(170.0f));
            ImGui::SetNextItemWidth(Px(width));
            return id;
        };
        if (DrawPhysicsEntry(entry) || DrawAudioEntry(entry))
            return;
        auto& state = m_Scene->GetRenderWorld().Settings.Piplinestate;
        switch (entry.Id)
        {
            // Transform.
            case Item::GizmoSize:
                ImGui::SliderFloat(row("##GizmoSize", 120.0f), &m_GizmoSize, 60.0f, 220.0f, "%.0f px");
                break;
            case Item::RPicksScaleTool:
                toggle(m_RPicksScaleTool);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Off: R over the view rotates from the pointer (G moves, S scales, as in Blender).\n"
                                      "On: R is the scale tool's key everywhere; G and S stay modal.");
                break;
            // Camera Options.
            case Item::ViewPerspective:
            case Item::ViewTop:
            case Item::ViewBottom:
            case Item::ViewFront:
            case Item::ViewBack:
            case Item::ViewRight:
            case Item::ViewLeft:
            {
                const size_t index    = size_t(entry.Id) - size_t(Item::ViewPerspective);
                const bool   selected = index == 0 ? !m_Camera.IsOrthographic() :
                                                     m_Camera.IsOrthographic() && m_ViewName == ViewNames[index];
                if (DrawItem(entry, selected, !Is2D()))
                {
                    m_Camera.SetView(EditorCamera::View(index));
                    m_ViewName = ViewNames[index];
                }
                break;
            }
            case Item::Orthographic:
                if (bool orthographic = m_Camera.IsOrthographic(); DrawItem(entry, orthographic, !Is2D()))
                    m_Camera.SetOrthographic(!orthographic);
                break;
            case Item::CameraSpeed:
            {
                float speed = m_Camera.GetFlySpeed();
                if (ImGui::SliderFloat(row("##speed", 120.0f),
                                       &speed,
                                       EditorCamera::MinFlySpeed,
                                       EditorCamera::MaxFlySpeed,
                                       "%.1f m/s",
                                       ImGuiSliderFlags_Logarithmic))
                    m_Camera.SetFlySpeed(speed);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Fly speed (right mouse + WASD/QE, Shift for faster); the wheel adjusts it while flying");
                break;
            }
            case Item::View2D:
                if (DrawItem(entry, Is2D(), !m_Playing && !UsesSceneCamera() && !IsGizmoDragging()))
                    Set2D(!Is2D());
                break;
            case Item::FrameSelected:
                if (DrawItem(entry, false, bool(m_Hierarchy.GetSelected())))
                    FocusSelection();
                if (m_Hierarchy.DrawAlignment)
                    m_Hierarchy.DrawAlignment();
                break;
            case Item::GameView:
                toggle(m_GameView);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Render as the game would: no icons, grid or selection outline");
                break;
            case Item::EditorCameraInPlay:
                toggle(m_UseEditorCameraInPlay);
                break;
            // View Mode.
            case Item::ModeLit:
            case Item::ModeBaseColor:
            case Item::ModeNormals:
            case Item::ModeWireframe:
            case Item::ModeRayTracedInstances:
            case Item::ModePathTraced:
            case Item::ModeRayTracedShadowMask:
            case Item::ModeProbeWeights:
            case Item::ModeIndirectDiffuse:
            case Item::ModeShadowCascades: {
                const SceneViewMode modes[]     = {SceneViewMode::Lit,
                                                   SceneViewMode::BaseColor,
                                                   SceneViewMode::Normals,
                                                   SceneViewMode::Wireframe,
                                                   SceneViewMode::ShadowCascades,
                                                   SceneViewMode::RayTracedInstances,
                                                   SceneViewMode::ReflectionProbeWeights, SceneViewMode::IndirectDiffuse,
                                                   SceneViewMode::RayTracedShadowMask, SceneViewMode::PathTraced};
                const auto          mode        = modes[size_t(entry.Id) - size_t(Item::ModeLit)];
                const char*         unavailable = nullptr;
                if (mode == SceneViewMode::IndirectDiffuse && (!m_Scene || !RenderHardware::FindSharedDevice() ||
                    !m_Scene->GetRenderWorld().Settings.IrradianceVolumes.Enabled))
                    unavailable = "Irradiance volumes are unavailable or disabled for this scene.";
                if (mode == SceneViewMode::ReflectionProbeWeights)
                {
                    auto device = RenderHardware::FindSharedDevice();
                    if (!device || !device->SupportsCubeArrays())
                        unavailable = "The device does not support cube arrays.";
                    else if (m_Scene && !m_Scene->GetRenderWorld().Settings.ReflectionProbes.Enabled)
                        unavailable = "Reflection probes are disabled for this scene.";
                }
                if (mode == SceneViewMode::PathTraced)
                {
                    auto device = RenderHardware::FindSharedDevice();
                    if (!device || !device->GetRayTracingCapabilities().RayTracingPipeline)
                        unavailable = "Reference rendering requires VK_KHR_ray_tracing_pipeline.";
                }
                if (mode == SceneViewMode::RayTracedInstances || mode == SceneViewMode::RayTracedShadowMask)
                {
                    auto device = RenderHardware::FindSharedDevice();
                    if (!device || (mode == SceneViewMode::RayTracedShadowMask && !device->GetRayTracingCapabilities().RayTracingPipeline))
                        unavailable = "VK_KHR_ray_tracing_pipeline is unsupported or disabled by KANS_RAY_TRACING=0.";
                    else if (mode == SceneViewMode::RayTracedInstances && !device->GetRayTracingCapabilities().RayQuery)
                        unavailable = "Instance inspection requires VK_KHR_ray_query.";
                    else if (m_Scene && !m_Scene->GetRenderWorld().Settings.RayTracing.Enabled)
                        unavailable = "Ray tracing is disabled for this scene.";
                    else if (mode == SceneViewMode::RayTracedShadowMask && m_Scene &&
                             !m_Scene->GetRenderWorld().Settings.RayTracedShadows.Enabled)
                        unavailable = "Ray traced shadows are disabled for this scene.";
                }
                ImGui::BeginDisabled(unavailable != nullptr);
                if (DrawItem(entry, m_ViewMode == mode))
                {
                    if (mode == SceneViewMode::RayTracedShadowMask && m_Client)
                        m_Client->ShadowMaskSlice = m_ViewMode == mode ? m_Client->ShadowMaskSlice + 1 : 0;
                    m_ViewMode = mode;
                }
                if (!unavailable && mode == SceneViewMode::RayTracedShadowMask && m_Client && m_Scene &&
                    ImGui::IsItemHovered())
                {
                    const auto& ids = m_Client->GetLastResult().FrameStats.RayTracedShadows.LightIDs;
                    if (!ids.empty())
                    {
                        auto light = m_Scene->GetEntityByUUID(UUID(ids[m_Client->ShadowMaskSlice % ids.size()]));
                        if (light)
                            ImGui::SetTooltip("%s (select again for next light)", EntityLabel(light).c_str());
                    }
                }
                ImGui::EndDisabled();
                if (unavailable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("%s", unavailable);
                break;
            }
            case Item::BufferNone:
                if (DrawItem(entry, !m_BentNormalsDebug && !m_AmbientOcclusionDebug && m_ReflectionDebug == 0))
                    m_BentNormalsDebug = false, m_AmbientOcclusionDebug = false, m_ReflectionDebug = 0;
                break;
            case Item::BufferBentNormals:
                if (DrawItem(entry, m_BentNormalsDebug))
                    m_BentNormalsDebug = true, m_AmbientOcclusionDebug = false, m_ReflectionDebug = 0;
                break;
            case Item::BufferAmbientOcclusion:
                if (DrawItem(entry, m_AmbientOcclusionDebug))
                    m_BentNormalsDebug = false, m_AmbientOcclusionDebug = true, m_ReflectionDebug = 0;
                break;
            case Item::BufferReflections:
            case Item::BufferReflectionHitMask:
            case Item::BufferReflectionSource:
            {
                const int mode = entry.Id == Item::BufferReflections ? 1 : entry.Id == Item::BufferReflectionHitMask ? 2 : 3;
                if (DrawItem(entry, !m_BentNormalsDebug && !m_AmbientOcclusionDebug && m_ReflectionDebug == mode))
                    m_BentNormalsDebug = false, m_AmbientOcclusionDebug = false, m_ReflectionDebug = mode;
                break;
            }
            // Show.
            case Item::ShowVolumes:
                toggle(m_ShowVolumes);
                break;
            case Item::ShowCameraProbes:
                toggle(m_ShowCameraProbes);
                break;
            case Item::ShowVolumeSamples:
                toggle(m_ShowVolumeSamples);
                break;
            case Item::ShowProbes:
                toggle(m_ShowProbes);
                break;
            case Item::ShowGrid:
                toggle(state.EnableGridShader);
                break;
            case Item::ShowOutline:
                toggle(state.EnableOutline);
                break;
            case Item::ShowStencil:
                toggle(state.EnableStencil);
                break;
            case Item::ShowTake:
                toggle(m_ShowTake);
                break;
            case Item::ShowIcons:
                toggle(m_ShowIcons);
                break;
            case Item::ShowDebugNormals:
                toggle(state.EnableDebugNormal);
                break;
            // Performance and Scalability.
            case Item::Scalability:
            {
                const int quality = int(m_Client->GetQuality());
                for (int tier = 0; tier < 4; ++tier)
                {
                    ImGui::PushID(tier);
                    if (Widgets::IconMenuItem(nullptr, ScalabilityTierNames[tier], nullptr, quality == tier))
                        m_Client->SetQuality(ScalabilityTier(tier));
                    ImGui::PopID();
                }
                break;
            }
            case Item::GpuTarget:
            {
                auto& dynamic  = m_Client->GetDynamicResolution();
                float targetMs = float(dynamic.TargetMilliseconds);
                ImGui::BeginDisabled(m_Camera.GetAntiAliasing() != AntiAliasing::TAA);
                if (ImGui::DragFloat(row("##GpuTarget", 120.0f), &targetMs, .1f, 0.f, 100.f, "%.1f ms"))
                    dynamic.TargetMilliseconds = std::clamp(targetMs, 0.0f, 100.0f);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("Dynamic resolution keeps the GPU frame time under this target (TAA only)");
                break;
            }
            case Item::AntiAliasing:
            {
                // The group fills the popup, so give the popup a width first.
                ImGui::Dummy({Px(300.0f), 0.0f});
                auto                   antiAliasing = m_Camera.GetAntiAliasing();
                auto                   upscaling    = m_Camera.GetUpscaling();
                auto                   settings     = m_Camera.ResolvePostProcess(m_Scene->GetPostProcessSettings());
                const auto&            stats        = m_Client->GetLastResult().FrameStats;
                const AntiAliasingView view {stats.RenderSize, stats.DisplaySize};
                const auto             edits = DrawAntiAliasingGroup(antiAliasing, upscaling, settings.Temporal, &view);
                if (edits.Mode)
                    m_Camera.SetAntiAliasing(antiAliasing);
                if (edits.Upscaling)
                    m_Camera.SetUpscaling(upscaling);
                if (edits.Temporal)
                    m_Camera.SetPostProcessOverride(settings);
                break;
            }
            case Item::Statistics:
                toggle(m_ShowStats);
                break;
            // Viewport Options.
            case Item::ResetViewOptions:
                // The toolbar's options are saved per project; this puts them all back to their defaults.
                if (DrawItem(entry))
                    ApplyViewOptions({});
                break;
            case Item::ViewportPreferences:
                if (DrawItem(entry, false, bool(m_OpenPreferences)))
                    m_OpenPreferences();
                break;
            default:
                break;
        }
    }
} // namespace Kans
