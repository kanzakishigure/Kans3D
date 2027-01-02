#include "kspch.h"
#include "Kans3D/UI/PictureCanvas.h"
#include "Kans3D/Renderer/Camera/PictureCamera.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/UI/UICursor.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Renderer/View/RenderView.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
namespace Kans
{
    int UIContext::Rank(UUID id) const
    {
        bool covered = false;
        for (size_t i = m_Stack.size(); i > 0; --i)
        {
            auto& entry = m_Stack[i - 1];
            if (entry.ID == id)
                return covered ? -1 : int(i);
            covered |= !entry.Modal;
        }
        return 0;
    }

    bool Scene::PushScreen(UUID id)
    {
        auto e = GetEntityByUUID(id);
        if (!e || !IsEntityActive(e) || !e.HasComponent<UIScreenComponent>() ||
            e.GetComponent<UIScreenComponent>().Mode == UIScreenMode::Overlay)
            return false;
        m_UI.m_Commands.push_back({id, true});
        return true;
    }

    bool Scene::PopScreen()
    {
        auto id = m_UI.TopScreen();
        if (id == UUID(0))
            return false;
        m_UI.m_Commands.push_back({id, false});
        return true;
    }

    void Scene::FlushScreens()
    {
        auto&  commands = m_UI.m_Commands;
        size_t count    = 0;
        for (; count < commands.size() && count < 64; ++count)
        {
            auto [id, push] = commands[count];
            auto e          = GetEntityByUUID(id);
            if (!e || !e.HasComponent<UIScreenComponent>() || !IsEntityActive(e))
                continue;
            auto c = e.GetComponent<UIScreenComponent>();
            if (c.Mode == UIScreenMode::Overlay || (!push && m_UI.TopScreen() != id))
                continue;
            c.Visible = push;
            e.SetComponent<UIScreenComponent>(c);
            if (push && id != m_UI.TopScreen())
            {
                auto& stack = m_UI.m_Stack;
                auto  at =
                    std::find_if(stack.begin(), stack.end(), [id = id](const auto& item) { return item.ID == id; });
                if (at != stack.end())
                    stack.erase(at);
            }
            SyncScreens();
        }
        commands.erase(commands.begin(), commands.begin() + count);
        if (!commands.empty() && Log::GetCoreLogger())
            CORE_WARN("Deferring {} UI screen changes", commands.size());
        SyncScreens();
    }

    void Scene::SyncScreens()
    {
        auto& stack    = m_UI.m_Stack;
        auto  previous = m_UI.TopScreen();
        bool  wasModal = m_UI.Modal();
        if (!m_UI.m_Entering)
        {
            if (stack.empty())
                m_UI.m_BaseFocus = m_UI.Focus();
            else if (!m_UI.Focus() || m_UI.Focus().Entity == previous)
                stack.back().Saved = m_UI.Focus();
        }
        stack.erase(std::remove_if(stack.begin(),
                                   stack.end(),
                                   [&](auto& entry) {
                                       Entity e = GetEntityByUUID(entry.ID);
                                       if (!e || !IsEntityActive(e) || !e.HasComponent<UIScreenComponent>())
                                           return true;
                                       auto& c     = e.GetComponent<UIScreenComponent>();
                                       entry.Modal = c.Mode == UIScreenMode::Modal;
                                       return !c.Visible || c.Mode == UIScreenMode::Overlay;
                                   }),
                    stack.end());
        auto& additions = m_UI.m_Additions;
        additions.clear();
        for (auto handle : m_Registry.view<UIScreenComponent, IDComponent>())
        {
            Entity e {handle, this};
            auto&  c = e.GetComponent<UIScreenComponent>();
            if (c.Visible && c.Mode != UIScreenMode::Overlay && IsEntityActive(e) && !m_UI.Rank(e.GetUUID()))
                additions.emplace_back(c.SortOrder, e.GetUUID());
        }
        std::sort(additions.begin(), additions.end());
        for (auto& item : additions)
        {
            auto& c = GetEntityByUUID(item.second).GetComponent<UIScreenComponent>();
            stack.push_back({item.second, c.Mode == UIScreenMode::Modal, {}});
        }
        if (!stack.empty())
        {
            auto& c        = GetEntityByUUID(m_UI.TopScreen()).GetComponent<UIScreenComponent>();
            m_UI.m_Initial = c.InitialFocus;
            m_UI.m_Close   = c.CloseOnBack;
        }
        else
            m_UI.m_Initial.clear();
        if (previous != m_UI.TopScreen() || wasModal != m_UI.Modal())
        {
            m_UI.BlockGame |= wasModal || m_UI.Modal();
            m_UI.m_Changed = m_UI.m_Entering = true;
            m_UI.m_Restore                   = stack.empty() ? m_UI.m_BaseFocus : stack.back().Saved;
            if (!stack.empty() && m_UI.Focus().Entity == m_UI.TopScreen() && m_UI.Focus().Screen)
                m_UI.m_Restore = m_UI.Focus();
        }
    }

    void Scene::UpdateUI(const UIInputState& input, const UIViewport& viewport, float seconds)
    {
        auto loadRequests = TrackLoadRequests();
        KANS_PROFILE_SCOPE("Scene UI input and update");
        m_UIViewport   = viewport;
        m_UI.BlockGame = m_UI.Modal();
        FlushScreens();
        GetRenderWorld().Synchronize();
        const auto   settings = GetPicture();
        const auto   layout   = LayoutPicture(settings, glm::uvec2(viewport.Pixels()));
        const auto   canvas   = PictureCanvas(viewport, settings);
        auto         runtime  = MakeRuntimeView(*this, layout.Size);
        RenderCamera camera {};
        camera.viewMatrix = glm::mat4(1);
        if (runtime)
            camera = runtime->Scene.sceneCamera;
        auto& world    = GetRenderWorld();
        auto  surfaces = world.CollectUIs(camera);
        surfaces.erase(std::remove_if(surfaces.begin(), surfaces.end(), [](const auto& ui) { return !ui.Screen; }),
                       surfaces.end());
        const auto size = layout.Size;
        if (runtime)
        {
            const auto               passes = world.Cameras();
            std::unordered_set<UUID> seen;
            int                      rank = int(passes.size());
            for (auto it = passes.rbegin(); it != passes.rend(); ++it, --rank)
            {
                const auto rect = it->Pixels(size);
                const auto area = CameraLayout(layout, rect);
                if (it->Settings.Output.IsValid() || !area.Contains(viewport.Map(input.Pointer)))
                    continue;
                RenderView visible;
                auto&      eye = visible.Scene.sceneCamera;
                eye            = it->CameraFor(area.Size);
                // Sort from the same snapped camera as rendering. Apply its final
                // displacement to the input rectangle, without moving the sort origin.
                const auto shift = settings.SnapCamera && settings.Mode != PictureMode::Window ?
                                       SnapPictureCamera(eye, area) :
                                       glm::vec2(0);
                glm::mat4 placement(1);
                const auto offset  = canvas.Map(viewport.Origin + (glm::vec2(area.Offset) + shift) / viewport.Scale);
                const auto extent  = glm::vec2(area.Extent) * canvas.Scale / viewport.Scale;
                const auto pixels = canvas.Pixels();
                placement[0][0]   = extent.x / pixels.x;
                placement[1][1]   = extent.y / pixels.y;
                placement[3][0]   = (2.f * offset.x + extent.x) / pixels.x - 1.f;
                placement[3][1]   = 1.f - (2.f * offset.y + extent.y) / pixels.y;
                const auto sorting = std::make_shared<ViewSorting>(world.CollectSorting(visible));
                for (auto& ui : world.CollectUIs(eye, world.ResolveVisibility(visible)))
                    if (!ui.Screen && seen.insert(ui.EntityID).second)
                    {
                        ui.CameraRank      = rank;
                        ui.InputSorting    = sorting;
                        ui.InputDistance   = sorting->Distance(ui.WorldBounds.Center() - eye.Position);
                        ui.InputProjection = placement * eye.camera.GetProjectionMatrix() * eye.viewMatrix;
                        surfaces.push_back(std::move(ui));
                    }
                if (it->Settings.Clear == CameraClear::Sky || it->Settings.Clear == CameraClear::Colour)
                    break;
            }
        }
        auto assets = GetRenderWorld().GetAssetManager();
        for (const auto& surface : surfaces)
            surface.Instance->SetTableAssets(assets);
        m_UI.CursorPicture = [this, assets](AssetID id) -> std::optional<Ref<const TextureAsset>> {
            if (!assets || !m_UI.Cursors)
                return {};
            return m_UI.Cursors->Picture(*assets, id);
        };
        m_UI.SetFonts(nullptr, [assets](AssetID id) -> Ref<const FontAsset> {
            if (!assets)
                return {};
            auto loaded = assets->Request<FontAsset>(id);
            return loaded.IsReady() ? loaded.Asset : Ref<const FontAsset>();
        });
        m_UI.SpriteTimeScale = m_TimeScale;
        m_UI.Process(input,
                     surfaces,
                     canvas,
                     runtime ? camera.camera.GetProjectionMatrix() * camera.viewMatrix : glm::mat4(1),
                     seconds);
    }
} // namespace Kans
