#include "KansEditorCore/Viewport/ViewportClient.h"
#include "Kans3D/Core/Application.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/RHI/DeviceLost.h"
#include "Kans3D/Renderer/Camera/GameView.h"
#include "Kans3D/Renderer/Camera/PictureCamera.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Scene/Entity.h"
#include "KansEditorCore/Gizmo/Planar.h"
#include "KansEditorCore/Renderer/EditorRenderFeatures.h"
#include "KansEditorCore/Viewport/ViewportImage.h"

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
        RegisterGameFeatures(m_Features, RegisterDefaultEditorFeatures);
    }

    uintptr_t ViewportClient::GetOutput() const
    {
        if (m_CameraPicture)
            return m_CameraPicture->GetImGuiTextureID();
        return m_Target->GetColors().empty() ? 0 : m_Target->GetOutput(0);
    }

    ViewportClient::~ViewportClient()
    {
        RenderHardware::WaitForShutdown(*m_Renderer->GetDevice());
        m_Last = {};
        EndSceneRenderPreparation();
        m_Readback = {};
        m_Target.reset();
    }

    void ViewportClient::SetScene(Ref<Scene> scene, std::string visibilityKey, bool resumeTab)
    {
        if (scene != m_Scene)
        {
            m_Surroundings.clear();
            if (!resumeTab || !scene)
                EndSceneRenderPreparation();
        }
        if (!resumeTab && m_Scene && scene && scene != m_Scene)
        {
            const auto& previous         = m_Scene->GetRenderWorld();
            auto&       world            = scene->GetRenderWorld();
            world.Settings               = previous.Settings;
            world.EnvironmentPath        = previous.EnvironmentPath;
            world.EnvironmentRoot        = previous.EnvironmentRoot;
        }
        if (!resumeTab && scene && (scene != m_Scene || !visibilityKey.empty()))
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
        EndSceneRenderPreparation();
        m_Preparing            = m_Scene;
        m_RenderedOpeningFrame = false;
        if (m_Assets && m_Scene)
            m_Preparation = m_Assets->PrepareAsyncMaterials();
    }

    void ViewportClient::EndSceneRenderPreparation()
    {
        m_Preparation.reset();
        m_Preparing.reset();
    }

    void ViewportClient::SetAssetManager(AssetManager* assets)
    {
        EndSceneRenderPreparation();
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
            view.Exposure                     = PreviewExposure;
            view.RenderLayers                 = VisibleRenderLayers;
            view.LayerColours                 = LayerColours || SortingColours;
            view.SortingColours               = SortingColours;
            view.DebugMode                    = m_ViewMode;
            view.ShadowMaskSlice = ShadowMaskSlice;
            view.PathTracer = PathTracer;
            view.Grid                         = m_Grid;
            view.AntiAliasing                 = Planar ? AntiAliasing::None : camera.GetAntiAliasing();
            view.UnlitSprites                 = UnlitSprites;
            if (Planar && IsolatedLayer)
                Gizmo::IsolateLayer(*m_Scene, view, *IsolatedLayer);
            if (Planar)
            {
                view.Scene.sceneCamera.camera.SetAntiAliasing(AntiAliasing::None);
                // Only picture composition has a second target for sharp sprites.
                view.SeparatePixelSprites = false;
            }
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
            if (ShowPixels)
                view.Picture = m_Scene->GetPicture();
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
        if (m_MaterialDrawPending)
            return true;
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
            m_CameraPicture.reset();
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
            view.GameCameras       = true;
            if (!backdrop)
                view.Picture = runtime->Picture;
            view.ConstrainPicture = runtime->ConstrainPicture;
            if (!backdrop && SoloCamera)
                if (auto selected = m_Scene->GetEntityByUUID(SoloCamera);
                    selected && selected.HasComponent<CameraComponent>())
                {
                    const auto& settings = selected.GetComponent<CameraComponent>();
                    CameraPass  pass {SoloCamera, {}, settings, m_Scene->GetWorldTransform(selected)};
                    if (settings.Output.IsValid())
                    {
                        const auto* app = Application::TryGet();
                        float       time =
                            app ? app->GetTime() :
                                  std::chrono::duration<float>(std::chrono::steady_clock::now() - m_StartTime).count();
                        m_CameraPicture = m_Renderer->PreviewCamera(m_Scene->GetRenderWorld(),
                                                                    pass,
                                                                    m_Assets,
                                                                    app ? app->GetFrameNumber() : uint64_t(time * 1000),
                                                                    time);
                        if (m_CameraPicture)
                        {
                            m_LastWasEditor = false;
                            m_Last          = {};
                            m_Last.View.Scene.sceneCamera =
                                pass.CameraFor({m_CameraPicture->GetWidth(), m_CameraPicture->GetHeight()});
                            hasCamera = true;
                            return;
                        }
                    }
                    view.Scene.sceneCamera = pass.CameraFor(m_Size);
                    view.GameCameras       = false;
                    view.SkipPostEffects   = !settings.PostEffects;
                    if (settings.Clear != CameraClear::Sky)
                        view.ClearColour = settings.Clear == CameraClear::Colour ? settings.ClearColour : glm::vec4(0);
                }
            view.FrameTimeDelta    = runtime->FrameTimeDelta;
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
        m_CameraPicture.reset();
        m_LastWasEditor = editorFeatures;
        if (view.ExtractWorldUI)
            view.Fade = m_Scene->TimelineFade();
        for (const char* name : EditorOnlyFeatures)
            m_Features.SetEnabled(name, editorFeatures);
        RefreshEnvironment();
        ConfigureWorldView(view, m_Size, m_Assets, m_Features, m_Quality, m_DynamicResolution,
                           *m_Lighting, m_EnvironmentSource, UseProjectSpotShadows);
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
        view.Highlights          = std::move(m_Highlights);
        if (editorFeatures)
            m_LastEditorHighlights = view.Highlights;
        view.Preview             = std::move(m_Preview);
        if (editorFeatures)
        {
            view.Gizmo = std::move(m_Gizmo);
            view.Draws = std::move(m_Surroundings);
        }
        m_Gizmo.clear();
        m_Highlights             = {};
        m_Preview.reset();
        auto renderStart = std::chrono::steady_clock::now();
        // Only count draws skipped by this view, since other views share the cache.
        const auto deferred = m_Assets ? m_Assets->DeferredMaterialDraws : 0;
        m_Last = m_Renderer->Render(m_Scene->GetRenderWorld(), view, *m_Target);
        m_MaterialDrawPending = m_Assets && m_Assets->DeferredMaterialDraws != deferred;
        auto renderMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - renderStart);
        if (renderMs.count() > 250 && Log::GetCoreLogger())
            CORE_INFO("Viewport render took {} ms", renderMs.count());
        if (IsOpeningScene())
        {
            if (!std::exchange(m_RenderedOpeningFrame, true))
                KANS_PROFILE_MESSAGE("First scene viewport frame");
            if (m_Last.Complete)
            {
                KANS_PROFILE_MESSAGE("Scene viewport ready");
                EndSceneRenderPreparation();
            }
        }
    }

    bool ViewportClient::RequestSnapshot()
    {
        return m_Scene && m_Size.x && m_Size.y && m_Readback.Request(*m_Renderer->GetDevice(), GetOutputTexture());
    }

    std::optional<ViewportClient::Snapshot> ViewportClient::PollSnapshot()
    {
        return m_Readback.Poll(*m_Renderer->GetDevice());
    }

    bool ViewportReadback::Request(RenderHardware::Device&                                device,
                                   const RenderHardware::Handle<RenderHardware::Texture>& color)
    {
        using namespace RenderHardware;
        if (!color || color->GetDesc().PixelFormat != Format::RGBA8Unorm)
            return false;
        const auto size = glm::uvec2(color->GetDesc().Width, color->GetDesc().Height);
        m_Snapshot =
            device.CreateBuffer({size_t(size.x) * size.y * 4, BufferUsage::CopyDestination, MemoryUsage::Readback});
        auto commands = device.CreateCommandList();
        commands->CopyTextureToBuffer(color, {}, m_Snapshot);
        device.Submit(commands);
        m_SnapshotSize = size;
        return true;
    }

    std::optional<ViewportReadback::Snapshot> ViewportReadback::Poll(RenderHardware::Device& device)
    {
        if (!m_Snapshot || !m_Snapshot->IsReadbackReady())
            return std::nullopt;
        Snapshot shot;
        shot.Width  = m_SnapshotSize.x;
        shot.Height = m_SnapshotSize.y;
        shot.Pixels = m_Snapshot->Read(0, size_t(shot.Width) * shot.Height * 4);
        m_Snapshot  = {};
        const size_t row = size_t(shot.Width) * 4;
        if (device.GetCoordinateConventions().Origin == RenderHardware::FramebufferOrigin::LowerLeft)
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

    ScenePickHit ViewportClient::Pick(const glm::mat4&           viewProjection,
                                      glm::uvec2                 pixel,
                                      bool                       materialDrop,
                                      std::vector<ScenePickHit>* stack)
    {
        if (!m_Scene)
            return {};
        RenderView view;
        view.Assets                       = m_Assets;
        view.Highlights.Isolate           = m_LastEditorHighlights.Isolate;
        if (Planar && m_LastWasEditor)
        {
            view.HasPlaneGlow = m_Last.View.HasPlaneGlow;
            view.HiddenParts = m_Last.View.HiddenParts;
            view.ShowOnly = m_Last.View.ShowOnly;
            view.Time     = m_Last.View.Time;
        }
        if (m_LastWasEditor)
            view.RenderLayers = VisibleRenderLayers;
        if (m_LastWasEditor && !m_Scene->GetPhysicsWorld())
            view.HiddenEntities = m_Visibility.Hidden();
        if ((!m_LastWasEditor || ShowPixels) && !m_CameraPicture)
            view.Picture = m_Scene->GetPicture();
        const auto layout = LayoutPicture(view.Picture, m_Size);
        // Camera rectangles and presentation shifts use top-left window pixels.
        // Only the public picker and its ID target use bottom-left coordinates.
        const glm::vec2 center(float(pixel.x) + .5f, float(m_Size.y) - float(pixel.y) - .5f);
        if (!layout.Contains(center))
            return {};
        auto& world = m_Scene->GetRenderWorld();
        auto  pick  = [&](const PictureLayout& area, glm::vec2 shift) {
            view.Viewport    = area.Size;
            const auto point = area.ToPicture(center - shift);
            auto       local = glm::uvec2(glm::clamp(point, glm::vec2(0), glm::vec2(area.Size) - 1.f));
            local.y          = area.Size.y - 1 - local.y;
            const auto mode = materialDrop ? Renderer::PickMode::MaterialDrop :
                              m_LastWasEditor ? Renderer::PickMode::EditorSelection : Renderer::PickMode::Surface;
            return m_Renderer->PickSceneSurface(world, view, local, mode, stack);
        };
        if (m_LastWasEditor || SoloCamera)
        {
            view.Scene.sceneCamera = m_Last.View.Scene.sceneCamera;
            if (view.Picture.Mode == PictureMode::Window)
                view.Scene.sceneCamera.camera =
                    Camera(viewProjection * glm::inverse(view.Scene.sceneCamera.viewMatrix));
            return pick(layout, m_Last.PictureShift);
        }
        const auto passes = world.Cameras();
        for (auto it = passes.rbegin(); it != passes.rend(); ++it)
        {
            const auto rect = it->Pixels(layout.Size);
            if (it->Settings.Output.IsValid() || !rect.z || !rect.w)
                continue;
            const auto area = CameraLayout(layout, rect);
            if (!area.Contains(center))
                continue;
            view.Scene.sceneCamera = it->CameraFor(area.Size);
            const auto shift       = view.Picture.Mode != PictureMode::Window && view.Picture.SnapCamera ?
                                         SnapPictureCamera(view.Scene.sceneCamera, area) :
                                         glm::vec2(0);
            auto       hit         = pick(area, shift);
            if (hit.EntityID || it->Settings.Clear == CameraClear::Colour || it->Settings.Clear == CameraClear::Sky)
                return hit;
        }
        return {};
    }
} // namespace Kans
