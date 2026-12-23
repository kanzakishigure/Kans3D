#include "KansEditorCore/ViewportClient.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Renderer/Features/BloomFeature.h"
#include "Kans3D/Renderer/Features/DepthOfFieldFeature.h"
#include "Kans3D/Renderer/Features/MaterialPassFeature.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Scene/Entity.h"
#include "KansEditorCore/Renderer/EditorRenderFeatures.h"
#include "KansEditorCore/ViewportImage.h"

namespace Kans
{
    namespace
    {
        // Editor overlays; game views (the scene camera) render without them.
        constexpr const char* EditorOnlyFeatures[] = {"EditorGrid", "EditorSelection", "EditorPreview", "TransformGizmo"};
    } // namespace

    ViewportClient::ViewportClient(std::filesystem::path visibilityFile) :
        m_Renderer(Renderer::Acquire()), m_Target(std::make_unique<ViewTarget>(m_Renderer->GetDevice())),
        m_Visibility(std::move(visibilityFile))
    {
        // Authored material passes first, then the editor features, in their drawing order.
        m_Features.Register("MaterialOutline",
                            std::make_unique<MaterialPassFeature>("Outline", RenderExtensionPoint::AfterTransparent));
        RegisterDefaultEditorFeatures(m_Features);
        // Post-processing reads the camera's settings (the editor or the scene camera).
        m_Features.Register("Depth of Field", std::make_unique<DepthOfFieldFeature>());
        m_Features.Register("Bloom", std::make_unique<BloomFeature>());
    }

    ViewportClient::~ViewportClient()
    {
        m_Last     = {};
        m_Snapshot = {};
        m_Target.reset();
        m_Renderer->GetDevice()->WaitIdle();
    }

    void ViewportClient::SetScene(Ref<Scene> scene, std::string visibilityKey)
    {
        if (scene != m_Scene)
        {
            m_OpeningScene = false;
            if (m_Assets)
                m_Assets->SetAsyncMaterialPipelines(false);
        }
        if (m_Scene && scene && scene != m_Scene)
        {
            const auto& previous         = m_Scene->GetRenderWorld();
            auto&       world            = scene->GetRenderWorld();
            world.Settings               = previous.Settings;
            world.EnvironmentPath        = previous.EnvironmentPath;
            world.EnvironmentRoot        = previous.EnvironmentRoot;
        }
        if (scene && (scene != m_Scene || !visibilityKey.empty()))
            m_Visibility.Load(*scene, std::move(visibilityKey));
        if (!scene)
            m_Visibility.Unload();
        m_Scene = std::move(scene);
        if (m_Scene && m_Assets)
        {
            m_Scene->SetPrefabAssetManager(&m_Assets->GetAssetManager());
            m_Scene->GetRenderWorld().SetAssetManager(&m_Assets->GetAssetManager());
        }
    }

    void ViewportClient::BeginSceneRenderPreparation()
    {
        m_OpeningScene         = true;
        m_RenderedOpeningFrame = false;
        if (m_Assets)
            m_Assets->SetAsyncMaterialPipelines(true);
    }

    void ViewportClient::SetAssetManager(AssetManager* assets)
    {
        // Results and views hold cache leases; drop them before the cache.
        m_Last   = {};
        m_Assets = assets ? m_Renderer->AcquireAssetCache(*assets) : nullptr;
        if (m_Scene)
        {
            m_Scene->SetPrefabAssetManager(assets);
            m_Scene->GetRenderWorld().SetAssetManager(assets);
        }
    }

    void ViewportClient::PrepareEnvironment(EnvironmentPrecomputeSizes sizes)
    {
        if (!m_Scene)
            return;
        m_EnvironmentSizes  = sizes;
        m_EnvironmentSource = m_Scene->GetRenderWorld().EnvironmentPath;
        if (auto lighting = m_Renderer->PrepareEnvironment(m_EnvironmentSource, sizes))
            m_Lighting = std::move(lighting);
    }

    void ViewportClient::RefreshEnvironment()
    {
        // The world names its environment; follow a change made elsewhere.
        const auto& source = m_Scene->GetRenderWorld().EnvironmentPath;
        if (m_EnvironmentSource.empty() || m_EnvironmentSource == source)
            return;
        m_EnvironmentSource = source;
        if (auto lighting = m_Renderer->PrepareEnvironment(m_EnvironmentSource, m_EnvironmentSizes))
            m_Lighting = std::move(lighting);
    }

    void ViewportClient::Resize(glm::uvec2 size)
    {
        m_Size = size;
        // Allocate inside the render boundary so a resize failure is retried next frame.
    }

    void ViewportClient::RenderEditor(const EditorCamera& camera, const std::string& name)
    {
        m_Target->TryRender(name, [&] {
            RenderView view;
            if (m_Scene && !m_Scene->GetPhysicsWorld())
                view.HiddenEntities = m_Visibility.Hidden();
            view.Scene.sceneCamera.Position   = camera.GetPosition();
            view.Scene.sceneCamera.viewMatrix = camera.GetViewMatrix();
            view.Scene.sceneCamera.camera     = camera;
            view.DebugMode                    = m_ViewMode;
            view.ShadowMaskSlice = ShadowMaskSlice;
            view.PathTracer = PathTracer;
            view.Grid                         = m_Grid;
            view.AntiAliasing                 = camera.GetAntiAliasing();
            view.Debug                        = m_Debug;
            // Orthographic front/back and side views get the grid plane they look at.
            if (camera.IsOrthographic())
            {
                const glm::vec3 forward = glm::abs(camera.Forward());
                const auto      plane   = forward.y >= forward.x && forward.y >= forward.z ? ViewGrid::Plane::XZ :
                                          forward.z >= forward.x                           ? ViewGrid::Plane::XY :
                                                                                             ViewGrid::Plane::YZ;
                view.Grids              = {{plane, glm::vec3(0.0f)}};
            }
            Render(std::move(view), true);
        });
    }

    bool ViewportClient::RenderGame() { return RenderGameView(false); }

    bool ViewportClient::RenderGameBackdrop()
    {
        namespace RH = RenderHardware;
        // A fixed-aspect camera renders at its aspect inside this size, as the game view letterboxes it.
        const glm::uvec2  full   = glm::max(m_Size, glm::uvec2(1));
        Entity            camera = m_Scene ? m_Scene->GetCameraEntity() : Entity {};
        ViewportImageRect fit {{0, 0}, glm::vec2(full), false};
        if (camera && camera.GetComponent<CameraComponent>().FixedAspectRatio)
            fit = FitViewportImage(
                {0, 0}, glm::vec2(full), camera.GetComponent<CameraComponent>().SceneCamera.GetAspectRatio());
        const glm::uvec2 image = glm::clamp(glm::uvec2(glm::round(fit.Size)), glm::uvec2(1), full);
        m_Size                 = image;
        const bool hasCamera   = RenderGameView(true);
        m_Size                 = full;
        const auto source      = GetOutputTexture();
        if (!source || image == full)
        {
            m_Backdrop = source;
            return hasCamera;
        }
        auto device = m_Renderer->GetDevice();
        if (!m_Backdrop || glm::uvec2(m_Backdrop->GetDesc().Width, m_Backdrop->GetDesc().Height) != full ||
            m_Backdrop->GetDesc().PixelFormat != source->GetDesc().PixelFormat)
        {
            RH::TextureDesc desc;
            desc.Width       = full.x;
            desc.Height      = full.y;
            desc.PixelFormat = source->GetDesc().PixelFormat;
            desc.Usage = RH::TextureUsage::RenderTarget | RH::TextureUsage::Sampled | RH::TextureUsage::CopyDestination |
                         RH::TextureUsage::CopySource;
            desc.DebugName = "Scene backdrop (letterboxed)";
            m_Backdrop     = device->CreateTexture(desc);
        }
        auto                commands = device->CreateCommandList();
        RH::RenderingDesc   bars;
        RH::ColorAttachment color;
        color.Target     = m_Backdrop;
        color.ClearColor = {0, 0, 0, 1};
        bars.Colors.push_back(color);
        commands->BeginRendering(bars);
        commands->EndRendering();
        RH::TextureCopyRegion region;
        region.DestinationX = (full.x - image.x) / 2;
        region.DestinationY = (full.y - image.y) / 2;
        region.Width        = image.x;
        region.Height       = image.y;
        commands->CopyTextureRegion(source, {}, m_Backdrop, {}, region);
        device->Submit(commands);
        return hasCamera;
    }

    bool ViewportClient::IsWaitingForAssets() const
    {
        if (m_Last.Complete)
            return false;
        const auto& missing = m_Last.MissingAssets.Items;
        return missing.empty() || std::any_of(missing.begin(), missing.end(), [](const auto& item) {
                   return !item.second; // Still loading; an error means it failed.
               });
    }

    bool ViewportClient::RenderGameView(bool backdrop)
    {
        bool       hasCamera = false;
        const bool rendered  = m_Target->TryRender(backdrop ? "Scene backdrop" : "Game view / camera preview", [&] {
            if (!m_Scene)
                return;
            auto runtime = MakeRuntimeView(*m_Scene, m_Size);
            if (!runtime)
                return;
            if (backdrop)
            {
                // The scene's cameras keep the aspect the scene views set; this copy takes ours.
                const auto& source = m_Scene->GetCameraEntity().GetComponent<CameraComponent>();
                if (!source.FixedAspectRatio)
                {
                    SceneCamera camera = source.SceneCamera;
                    camera.SetViewportSize(std::max(1u, m_Size.x), std::max(1u, m_Size.y));
                    runtime->Scene.sceneCamera.camera = camera;
                }
            }
            RenderView view;
            view.ExtractWorldUI    = !backdrop; // A backdrop leaves the scene's own UI out.
            view.Scene             = runtime->Scene;
            view.DebugMode         = SceneViewMode::Lit;
            m_Highlights           = {}; // Editor intents never reach a game view.
            m_LastEditorHighlights = {};
            m_Preview.reset();
            m_Gizmo.clear();
            hasCamera = true;
            Render(std::move(view), false);
        });
        return !rendered || hasCamera;
    }

    void ViewportClient::Render(RenderView view, bool editorFeatures)
    {
        if (!m_Scene)
            return;
        m_LastWasEditor = editorFeatures;
        for (const char* name : EditorOnlyFeatures)
            m_Features.SetEnabled(name, editorFeatures);
        RefreshEnvironment();
        view.Viewport            = m_Size;
        view.Assets              = m_Assets;
        view.Features            = &m_Features;
        view.Quality             = m_Quality;
        if (UseProjectSpotShadows)
            ApplyProjectSpotShadows(view);
        view.DynamicResolution   = m_DynamicResolution;
        if (editorFeatures && m_ReflectionDebug)
            view.DebugBuffer = m_ReflectionDebug == 1 ? RenderView::DebugBuffer::Reflections :
                                                        m_ReflectionDebug == 2 ? RenderView::DebugBuffer::ReflectionHitMask :
                                                                                RenderView::DebugBuffer::ReflectionSource;
        if (editorFeatures && m_AmbientOcclusionDebug)
            view.DebugBuffer = RenderView::DebugBuffer::AmbientOcclusion;
        if (editorFeatures && m_BentNormalsDebug)
            view.DebugBuffer = RenderView::DebugBuffer::BentNormals;
        view.Time                = OffscreenSession::Current ? OffscreenSession::Current->Time :
                                   std::chrono::duration<float>(std::chrono::steady_clock::now() - m_StartTime).count();
        // The reference renderer includes shader time in its accumulation key. Hold it
        // while sampling a shot. Changes in geometry, camera or lighting still reset it.
        if (OffscreenSession::Current && view.DebugMode == SceneViewMode::PathTraced &&
            m_Last.View.DebugMode == SceneViewMode::PathTraced)
            view.Time = m_Last.View.Time;
        view.ExtractWorld        = true;
        view.DrawEnvironment     = true;
        // The scene's environment settings apply; the editor's maps are reused when the scene
        // has none (or names the same map).
        view.UseWorldEnvironment = true;
        view.EnvironmentMaps     = {m_Lighting->Maps.IrradianceMap, m_Lighting->Maps.RadianceMap, m_EnvironmentSource, m_Lighting->Skybox, m_Lighting->ProbeSky};
        view.BrdfLUT             = m_Lighting->BrdfLUT;
        view.Highlights          = std::move(m_Highlights);
        if (editorFeatures)
            m_LastEditorHighlights = view.Highlights;
        view.Preview             = std::move(m_Preview);
        if (editorFeatures)
            view.Gizmo = std::move(m_Gizmo);
        m_Gizmo.clear();
        m_Highlights             = {};
        m_Preview.reset();
        auto renderStart = std::chrono::steady_clock::now();
        m_Last = m_Renderer->Render(m_Scene->GetRenderWorld(), view, *m_Target);
        auto renderMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - renderStart);
        if (renderMs.count() > 250 && Log::GetCoreLogger())
            CORE_INFO("Viewport render took {} ms", renderMs.count());
        if (m_OpeningScene)
        {
            if (!std::exchange(m_RenderedOpeningFrame, true))
                KANS_PROFILE_MESSAGE("First scene viewport frame");
            if (m_Last.Complete)
            {
                KANS_PROFILE_MESSAGE("Scene viewport ready");
                m_OpeningScene = false;
                if (m_Assets)
                    m_Assets->SetAsyncMaterialPipelines(false);
            }
        }
    }

    bool ViewportClient::RequestSnapshot()
    {
        using namespace RenderHardware;
        const auto& colors = m_Target->GetColors();
        if (!m_Scene || colors.empty() || !colors[0] || m_Size.x == 0 || m_Size.y == 0 ||
            colors[0]->GetDesc().PixelFormat != Format::RGBA8Unorm)
            return false;
        const auto& device = m_Renderer->GetDevice();
        const auto  size   = glm::uvec2(colors[0]->GetDesc().Width, colors[0]->GetDesc().Height);
        m_Snapshot = device->CreateBuffer({size_t(size.x) * size.y * 4, BufferUsage::CopyDestination, MemoryUsage::Readback});
        auto commands = device->CreateCommandList();
        commands->CopyTextureToBuffer(colors[0], {}, m_Snapshot);
        device->Submit(commands);
        m_SnapshotSize = size;
        return true;
    }

    std::optional<ViewportClient::Snapshot> ViewportClient::PollSnapshot()
    {
        if (!m_Snapshot || !m_Snapshot->IsReadbackReady())
            return std::nullopt;
        Snapshot shot;
        shot.Width  = m_SnapshotSize.x;
        shot.Height = m_SnapshotSize.y;
        shot.Pixels = m_Snapshot->Read(0, size_t(shot.Width) * shot.Height * 4);
        m_Snapshot  = {};
        const size_t row = size_t(shot.Width) * 4;
        if (m_Renderer->GetDevice()->GetCoordinateConventions().Origin == RenderHardware::FramebufferOrigin::LowerLeft)
            for (size_t y = 0; y < shot.Height / 2; ++y)
                std::swap_ranges(shot.Pixels.begin() + y * row,
                                 shot.Pixels.begin() + (y + 1) * row,
                                 shot.Pixels.begin() + (shot.Height - y - 1) * row);
        for (size_t i = 3; i < shot.Pixels.size(); i += 4)
            shot.Pixels[i] = 255;
        return shot;
    }

    const std::unordered_set<UUID>& ViewportClient::HiddenInEditor() const
    {
        static const std::unordered_set<UUID> empty;
        // Overlay gathering uses the exact flattened snapshot of the image on screen.
        return m_Scene && !m_Scene->GetPhysicsWorld() && m_LastWasEditor ? m_Last.View.HiddenHierarchy : empty;
    }

    ScenePickHit ViewportClient::Pick(const glm::mat4& viewProjection, glm::uvec2 pixel)
    {
        if (!m_Scene)
            return {};
        RenderView view;
        view.Assets                       = m_Assets;
        view.Highlights.Isolate           = m_LastEditorHighlights.Isolate;
        if (m_LastWasEditor && !m_Scene->GetPhysicsWorld())
            view.HiddenEntities = m_Visibility.Hidden();
        view.Viewport                     = m_Size;
        view.Scene.sceneCamera.camera     = Camera(viewProjection);
        view.Scene.sceneCamera.viewMatrix = glm::mat4(1);
        return m_Renderer->PickSceneSurface(m_Scene->GetRenderWorld(), view, pixel);
    }
} // namespace Kans
