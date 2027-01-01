void Renderer::ComposeCamera(ViewTarget&                                            source,
                             const RenderHardware::Handle<RenderHardware::Texture>& colour,
                             const RenderHardware::Handle<RenderHardware::Texture>& depth,
                             glm::uvec4                                             rect,
                             CameraClear                                            clear,
                             bool                                                   seed,
                             bool                                                   linear,
                             bool                                                   erase,
                             FrameProfiler*                                         timing,
                             uint64_t                                               frame,
                             const PictureSettings*                                 picture,
                             glm::vec2                                              shift,
                             bool                                                   clearBars)
{
    using namespace RenderHardware;
    if (!m_CameraLayout)
    {
        SamplerDesc sampling;
        sampling.Min = sampling.Mag = sampling.Mip = Filter::Nearest;
        sampling.U = sampling.V                    = AddressMode::ClampToEdge;
        m_CameraSampler                            = m_Device->CreateSampler(sampling);
        m_CameraLayout                             = m_Device->CreateBindGroupLayout(
            {0, {{0, BindingType::CombinedTextureSampler}, {1, BindingType::CombinedTextureSampler}}});
    }
    const auto format   = colour->GetDesc().PixelFormat;
    if (CameraTextureOutput(format))
        rect.y = colour->GetDesc().Height - rect.y - rect.w;
    const bool fine     = picture && picture->Filter == PictureFilter::SharpSmooth;
    const bool padded   = fine || shift != glm::vec2(0);
    const bool smooth   = fine || (picture && picture->Filter == PictureFilter::Smooth);
    if (smooth && !m_SmoothSampler)
    {
        SamplerDesc sampler;
        sampler.Min = sampler.Mag = Filter::Linear;
        sampler.U = sampler.V = AddressMode::ClampToEdge;
        m_SmoothSampler       = m_Device->CreateSampler(sampler);
    }
    auto& pipeline = m_CameraPipelines[{format, bool(depth), clear, linear, erase, padded}];
    if (!pipeline)
    {
        const auto variant = padded ? 7u : CameraVariant(clear, format, erase);
        auto shader = Shaders::CameraPicture(variant).Create(*m_Device);
        if (auto* error = std::get_if<AssetError>(&shader))
            throw std::runtime_error(error->Message);
        PipelineDesc desc;
        desc.Program      = std::get<Handle<RenderHardware::Shader>>(shader);
        desc.GroupLayouts = {m_CameraLayout};
        ConfigureCameraPicture(desc, format, bool(depth), clear, erase);
        desc.DebugName = "Camera composition";
        pipeline       = m_Device->CreatePipeline(desc);
    }
    auto          group    = m_Device->CreateBindGroup({m_CameraLayout,
                                                        {{0,
                                                          {},
                                                          0,
                                                          0,
                                                          linear ? source.GetHDR() : source.GetColors().front(),
                                                          smooth ? m_SmoothSampler : m_CameraSampler},
                                                         {1, {}, 0, 0, source.GetDepth(), m_CameraSampler}}});
    auto          commands = m_Device->CreateCommandList();
    RenderingDesc output;
    output.Colors.push_back({colour, {}, LoadOp::Load});
    output.Depth.Target = depth;
    output.Depth.Load   = picture && clearBars ? LoadOp::Clear : LoadOp::Load;
    if (picture && clearBars)
    {
        output.Colors.front().Load       = LoadOp::Clear;
        const auto bars                  = picture->Bars;
        output.Colors.front().ClearColor = {bars.r, bars.g, bars.b, bars.a};
    }
    commands->BeginRendering(output);
    if (seed)
    {
        const auto size = source.GetSize();
        commands->SetViewport({-float(rect.x), -float(rect.y), float(size.x), float(size.y)});
        commands->SetScissor({0, 0, rect.z, rect.w});
    }
    else
    {
        // One extra source texel on each side lets the sampler extend edge pixels
        // through the fractional camera movement without exposing the clear colour.
        const auto pad = padded ? glm::vec2(rect.z, rect.w) / glm::vec2(source.GetSize()) : glm::vec2(0);
        commands->SetViewport({float(rect.x) + shift.x - pad.x,
                               float(rect.y) + shift.y - pad.y,
                               float(rect.z) + 2 * pad.x,
                               float(rect.w) + 2 * pad.y});
        commands->SetScissor({int32_t(rect.x), int32_t(rect.y), rect.z, rect.w});
    }
    commands->BindPipeline(pipeline);
    commands->BindGroup(group);
    commands->Draw(3);
    commands->EndRendering();
    if (colour->GetDesc().MipLevels > 1)
        commands->GenerateMips(colour);
    if (timing)
    {
        PassStatistics pass;
        pass.Name           = picture ? "Enlarge picture" : "Compose camera";
        pass.Culled         = false;
        pass.ExecutionIndex = 0;
        pass.ID             = GraphNameID(pass.Name, false, 0);
        if (auto pool = timing->Begin(*m_Device, frame, {pass}))
        {
            commands->WriteTimestamp(pool, 0, true);
            commands->WriteTimestamp(pool, 1);
        }
    }
    m_Device->Submit(commands);
}

Ref<Texture2D> Renderer::PreviewCamera(RenderWorld&                             world,
                                       const CameraPass&                        pass,
                                       const std::shared_ptr<RenderAssetCache>& assets,
                                       uint64_t                                 frame,
                                       float                                    time)
{
    const auto id = pass.Settings.Output;
    if (!assets || !id.IsValid())
        return {};
    auto source = assets->GetAssetManager().Request<TextureAsset>(id);
    if (!source.IsReady() || !source.Asset->Resident().RenderTexture || !source.Asset->Resident().RenderTexture->Camera)
        return {};
    assets->SetCameraDemand(id, true);
    glm::uvec2 size;
    uint64_t   requests;
    if (assets->CameraDue(id, frame, time, size, requests) && CaptureCamera(world, pass, assets, {}, {}, time))
        assets->CameraComplete(id, frame, time, requests);
    return assets->GetTexture(id);
}

bool Renderer::CaptureCamera(RenderWorld&                             world,
                             const CameraPass&                        pass,
                             const std::shared_ptr<RenderAssetCache>& assets,
                             std::optional<uint32_t>                  layers,
                             std::optional<std::unordered_set<UUID>>  objects,
                             float                                    time)
{
    auto id    = pass.Settings.Output;
    auto asset = assets->GetAssetManager().Request<TextureAsset>(id);
    if (!asset.IsReady() || !asset.Asset->Resident().RenderTexture || !asset.Asset->Resident().RenderTexture->Camera)
        return false;
    auto texture = assets->GetTextureResource(id);
    if (!texture)
        return false;
    auto rect = pass.Pixels({texture->GetDesc().Width, texture->GetDesc().Height});
    if (!rect.z || !rect.w)
        return false;
    RenderView view;
    view.LinearCapture     = texture->GetDesc().PixelFormat == RenderHardware::Format::RGBA16Float;
    view.Time              = time;
    view.ReadOnlyParticles = true;
    view.Viewport          = {rect.z, rect.w};
    view.Assets            = assets;
    view.ExtractWorld = view.UseWorldEnvironment = true;
    view.Scene.sceneCamera                       = pass.CameraFor(view.Viewport);
    view.OverrideCameraLayers                    = layers.has_value() || objects.has_value();
    view.RenderLayers                            = layers.value_or(UINT32_MAX);
    view.ShowOnly                                = std::move(objects);
    view.SkipPostEffects                         = !pass.Settings.PostEffects;
    view.LightweightCapture                      = !pass.Settings.FullQuality;
    if (view.LightweightCapture)
    {
        view.AntiAliasing = AntiAliasing::None;
        view.Upscaling    = UpscalingSettings {};
    }
    if (pass.Settings.Clear != CameraClear::Sky)
    {
        view.DrawEnvironment = false;
        view.ClearColour     = pass.Settings.Clear == CameraClear::Colour ? pass.Settings.ClearColour : glm::vec4(0);
    }
    ViewTarget image(m_Device);
    auto       result = RenderSingle(world, view, image);
    if (!result.Complete)
        return false;
    ComposeCamera(image, texture, {}, rect, pass.Settings.Clear, false, result.View.LinearResult);
    return result.Complete;
}

RenderResult Renderer::Render(RenderWorld& world, const RenderView& input, ViewTarget& target)
{
    if (input.Picture.Mode != PictureMode::Window && input.Picture.Valid())
    {
        const auto start  = RenderClockMilliseconds();
        const auto window = input.Viewport == glm::uvec2(0) ? target.GetSize() : input.Viewport;
        const auto layout = LayoutPicture(input.Picture, window);
        const auto frame  = target.NextFrameNumber();
        target.Resize(window);
        if (!target.m_Picture)
            target.m_Picture = std::make_shared<ViewTarget>(m_Device, target.m_OutputCount, true);
        auto& source                  = *target.m_Picture;
        source.m_FrameNumber          = frame - 1;
        source.m_PresentationProfiler = &target.GetFrameProfiler();
        RenderView game               = input;
        game.Viewport                 = layout.Size;
        game.Picture.Mode             = PictureMode::Window;
        const auto requested          = input.AntiAliasing.value_or(input.Scene.sceneCamera.camera.GetAntiAliasing());
        game.SeparatePixelSprites     = input.Picture.Filter == PictureFilter::Smooth ||
                                        input.Picture.Filter == PictureFilter::SharpSmooth ||
                                        requested == AntiAliasing::TAA || requested == AntiAliasing::FXAA;
        // Screen visibility belongs to the scene, never to a camera's layer mask.
        game.DeferScreen = true;
        game.Fade        = {};
        auto& eye        = game.Scene.sceneCamera;
        auto  projection = eye.camera.GetProjectionMatrix();
        if (!input.ConstrainPicture && layout.Size.y)
        {
            projection[0][0] = projection[1][1] * float(layout.Size.y) / layout.Size.x;
            eye.camera.SetProjectionMatirx(projection);
        }
        const auto shift          = input.Picture.SnapCamera ? SnapPictureCamera(eye, layout) : glm::vec2(0);
        auto       result         = RenderCameras(world, game, source);
        result.PictureShift       = shift;
        auto&            profiler = target.GetFrameProfiler();
        const glm::uvec4 full(0, 0, layout.Size.x, layout.Size.y);
        auto present = [&](ViewTarget& image, glm::uvec4 rect, CameraClear clear, glm::vec2 offset, bool first) {
            const auto area = CameraLayout(layout, rect);
            if (!area.Extent.x || !area.Extent.y)
                return;
            ComposeCamera(image,
                          target.GetColors().front(),
                          target.GetDepth(),
                          {area.Offset, area.Extent},
                          clear,
                          false,
                          false,
                          false,
                          &profiler,
                          frame,
                          &input.Picture,
                          offset,
                          first);
            if (image.m_MaterialPixels)
                ComposeCamera(*image.m_MaterialPixels,
                              target.GetColors().front(),
                              target.GetDepth(),
                              {area.Offset, area.Extent},
                              CameraClear::Nothing,
                              false,
                              false,
                              false,
                              &profiler,
                              frame,
                              nullptr,
                              offset);
            if (game.SeparatePixelSprites && image.m_PixelSprites)
                ComposeCamera(*image.m_PixelSprites,
                              target.GetColors().front(),
                              {},
                              {area.Offset, area.Extent},
                              CameraClear::Depth,
                              false,
                              false,
                              false,
                              &profiler,
                              frame,
                              nullptr,
                              offset);
        };
        // Scale and displace the individual camera textures. Sampling the combined
        // picture here would let an earlier camera pull later layers past their edges.
        bool first = true;
        if (game.GameCameras && (game.Picture.SnapCamera || game.SeparatePixelSprites))
            for (const auto& pass : world.Cameras())
            {
                const auto rect = pass.Pixels(layout.Size);
                if (pass.Settings.Output.IsValid() || !rect.z || !rect.w)
                    continue;
                const auto image = source.m_CameraTargets.find(uint64_t(pass.EntityID));
                if (image == source.m_CameraTargets.end())
                    continue;
                auto       camera = pass.CameraFor({rect.z, rect.w});
                const auto offset =
                    game.Picture.SnapCamera ? SnapPictureCamera(camera, CameraLayout(layout, rect)) : glm::vec2(0);
                present(*image->second, rect, pass.Settings.Clear, offset, first);
                first = false;
            }
        if (first)
        {
            present(source, full, CameraClear::Colour, shift, true);
            if (source.m_MaterialPixels)
                ComposeCamera(*source.m_MaterialPixels,
                              source.GetColors().front(),
                              source.GetDepth(),
                              full,
                              CameraClear::Nothing,
                              false,
                              false,
                              false,
                              &profiler,
                              frame);
            if (game.SeparatePixelSprites && source.m_PixelSprites)
                ComposeCamera(*source.m_PixelSprites,
                              source.GetColors().front(),
                              {},
                              full,
                              CameraClear::Depth,
                              false,
                              false,
                              false,
                              &profiler,
                              frame);
        }
        {
            auto drawHud = [&](const RenderView& view, ViewTarget& destination) {
                auto overlay = RenderSingle(world, view, destination);
                result.Complete &= overlay.Complete;
                result.MissingAssets.Items.insert(overlay.MissingAssets.Items.begin(), overlay.MissingAssets.Items.end());
            };
            RenderView hud   = input;
            hud.ExtractWorld = false;
            hud.PostOnly = hud.SkipPostEffects = hud.ReadOnlyParticles = true;
            hud.AntiAliasing                                           = AntiAliasing::None;
            hud.Fade                                                   = input.Fade;
            if (input.ExtractWorld && input.ExtractWorldUI)
                for (auto& ui : world.CollectUIs(eye, input.HiddenEntities))
                    if (ui.Screen)
                        hud.UIs.push_back(std::move(ui));
            if (input.Picture.UI == PictureUI::InPicture && !hud.UIs.empty())
            {
                // Rasterize the HUD at the picture resolution, but composite it without camera motion.
                if (!target.m_PixelSprites)
                    target.m_PixelSprites = std::make_shared<ViewTarget>(m_Device, 1);
                auto& surface = *target.m_PixelSprites;
                surface.Resize(layout.Size);
                surface.m_PresentationProfiler  = &profiler;
                surface.m_FrameNumber           = frame;
                auto clear                      = surface.Target(RenderHardware::LoadOp::Clear);
                clear.Colors.front().ClearColor = {0, 0, 0, 0};
                auto list                       = m_Device->CreateCommandList();
                list->BeginRendering(clear);
                list->EndRendering();
                m_Device->Submit(list);
                hud.Viewport = layout.Size;
                for (auto& ui : hud.UIs)
                    ui.BlurBackground = source.GetColors().front();
                hud.Fade     = {};
                drawHud(hud, surface);
                ComposeCamera(surface,
                              target.GetColors().front(),
                              {},
                              {layout.Offset, layout.Extent},
                              CameraClear::Depth,
                              false,
                              false,
                              false,
                              &profiler,
                              frame);
                ComposeCamera(surface,
                              source.GetColors().front(),
                              {},
                              {0, 0, layout.Size.x, layout.Size.y},
                              CameraClear::Depth,
                              false,
                              false,
                              false,
                              &profiler,
                              frame);
                hud.Viewport = window;
                hud.Fade     = input.Fade;
                hud.UIs.clear();
                hud.ExtractWorldUI = false;
            }
            else if (input.Picture.UI == PictureUI::OverGame)
                for (auto& ui : hud.UIs)
                {
                    ui.CanvasSize = layout.Extent;
                    ui.Transform[3] += glm::vec4(glm::vec2(layout.Offset), 0, 0);
                }
            if (input.Fade.a > 0)
            {
                auto capture = hud;
                capture.UIs.clear();
                capture.ExtractWorldUI = false;
                capture.Viewport       = layout.Size;
                drawHud(capture, source);
            }
            if (!hud.UIs.empty() || hud.Fade.a > 0)
                drawHud(hud, target);
        }
        result.FrameStats.Frame             = frame;
        result.FrameStats.TotalMilliseconds = RenderClockMilliseconds() - start;
        result.FrameStats.Gpu               = profiler.Latest();
        result.CameraGpuMilliseconds        = result.FrameStats.Gpu ? result.FrameStats.Gpu->PassMilliseconds : 0;
        return result;
    }
    if (target.m_Picture)
    {
        target.m_Picture.reset();
        target.m_PixelSprites.reset();
        target.InvalidateTemporalHistory();
    }
    return RenderCameras(world, input, target);
}

// Compose cameras without recursively entering picture presentation. Each result owns a
// full view and frame statistics, including when a sharp layer needs another view.
RenderResult Renderer::RenderCameras(RenderWorld& world, const RenderView& input, ViewTarget& target)
{
    if (!input.GameCameras)
        return RenderSingle(world, input, target);
    const auto started = RenderClockMilliseconds();
    auto&      timing  = target.GetFrameProfiler();
    auto       profile = [&](RenderResult& result) {
        result.FrameStats.Gpu        = timing.Latest();
        result.CameraGpuMilliseconds = result.FrameStats.Gpu ? result.FrameStats.Gpu->PassMilliseconds : 0;
        if (result.CameraMilliseconds.size() > 1)
            result.FrameStats.TotalMilliseconds = RenderClockMilliseconds() - started;
        for (const auto& [name, elapsed] : result.CameraMilliseconds)
        {
            PassStatistics row;
            row.Name                  = "Camera " + name;
            row.ID                    = GraphNameID(row.Name, false, uint32_t(result.FrameStats.Passes.size()));
            row.Culled                = false;
            row.CpuRecordMilliseconds = elapsed;
            result.FrameStats.Passes.push_back(std::move(row));
        }
    };
    const auto cameras = world.Cameras();
    const auto size    = input.Viewport == glm::uvec2(0) ? target.GetSize() : input.Viewport;
    auto&      targets = target.m_CameraTargets;
    for (auto it = targets.begin(); it != targets.end();)
    {
        if (std::none_of(cameras.begin(), cameras.end(), [&](const CameraPass& pass) {
                return uint64_t(pass.EntityID) == it->first;
            }))
            it = targets.erase(it);
        else
            ++it;
    }
    const auto direct = [&](const CameraPass& pass) {
        return !pass.Settings.Output.IsValid() && pass.EntityID == input.Scene.sceneCamera.SourceEntity &&
               pass.Settings.Clear == CameraClear::Sky && pass.Settings.Rectangle == glm::vec4(0, 0, 1, 1) &&
               pass.Settings.PostEffects;
    };
    if (cameras.size() == 1 && direct(cameras.front()))
    {
        targets.clear();
        auto result = RenderSingle(world, input, target);
        result.CameraMilliseconds.emplace_back(cameras.front().Name, result.FrameStats.TotalMilliseconds);
        profile(result);
        return result;
    }
    auto assets = input.Assets;
    if (!assets && world.GetAssetManager())
        assets = AcquireAssetCache(*world.GetAssetManager());
    auto*        application = Application::TryGet();
    const auto   frame = input.RenderTextureFrame.value_or(application ? application->GetFrameNumber() :
                                                                         uint64_t(std::hash<float> {}(input.Time)));
    const double time  = application ? application->GetTime() : input.Time;
    std::vector<std::pair<std::string, double>> times;
    AssetLoadRequests                           missing;
    auto                                        merge = [&](const RenderResult& part) {
        for (const auto& [key, error] : part.MissingAssets.Items)
            if (!missing.Items[key])
                missing.Items[key] = error;
    };
    bool       simulated  = input.ReadOnlyParticles;
    // Material inputs belong to the camera that owns the geometry and projection.
    const bool presentIndividually =
        target.m_PresentationProfiler && (input.Picture.SnapCamera || input.SeparatePixelSprites);
    const bool sharedPost  = !presentIndividually && input.GetPostProcessSettings().Materials.empty() &&
                             input.GetPostProcessSettings() != PostProcessSettings {} &&
                             std::any_of(cameras.begin(), cameras.end(), [](const CameraPass& pass) {
                                return !pass.Settings.Output.IsValid() && pass.Settings.PostEffects;
                             });
    const bool mixed      = sharedPost && std::any_of(cameras.begin(), cameras.end(), [](const CameraPass& pass) {
                           return !pass.Settings.Output.IsValid() && !pass.Settings.PostEffects;
                            });
    auto       work       = std::make_shared<CameraWork>();
    const auto composition = target.GetFrameNumber() + 1;
    timing.Poll(composition);
    size_t     passes     = 1; // Picture clear.
    auto       submit     = [&](const auto& list) {
        PassStatistics pass;
        pass.Name           = "Compose cameras";
        pass.Culled         = false;
        pass.ExecutionIndex = 0;
        pass.ID             = GraphNameID(pass.Name, false, uint32_t(passes));
        if (auto pool = timing.Begin(*m_Device, composition, {pass}))
        {
            list->WriteTimestamp(pool, 0, true);
            list->WriteTimestamp(pool, 1);
        }
        m_Device->Submit(list);
    };
    auto       render     = [&](const CameraPass& pass, glm::uvec4 rect) {
        auto& image = targets[uint64_t(pass.EntityID)];
        if (!image)
            image = std::make_shared<ViewTarget>(m_Device, target.m_OutputCount);
        image->m_FrameNumber          = composition - 1;
        image->m_PresentationProfiler = &timing;
        auto view              = input;
        view.SeparatePixelSprites &= !pass.Settings.Output.IsValid();
        view.GameCameras       = false;
        view.SharedCameraWork  = work;
        view.Assets            = assets;
        view.Viewport          = {rect.z, rect.w};
        view.Scene.sceneCamera = pass.CameraFor(view.Viewport);
        if (input.Picture.SnapCamera && target.m_PresentationProfiler && !pass.Settings.Output.IsValid())
            SnapPictureCamera(view.Scene.sceneCamera, {view.Viewport, {}, view.Viewport});
        view.ReadOnlyParticles = simulated;
        view.SaveParticleDepth = !input.ReadOnlyParticles && !pass.Settings.Output.IsValid() &&
                                 pass.EntityID == input.Scene.sceneCamera.SourceEntity;
        view.DeferScreen       = true;
        view.Fade              = {};
        view.SkipPostEffects   = !pass.Settings.PostEffects || (!pass.Settings.Output.IsValid() && sharedPost);
        if (pass.Settings.Clear != CameraClear::Sky)
        {
            view.DrawEnvironment = false;
            view.ClearColour = pass.Settings.Clear == CameraClear::Colour ? pass.Settings.ClearColour : glm::vec4(0);
        }
        if (pass.Settings.Output.IsValid() && !pass.Settings.FullQuality)
        {
            view.LightweightCapture = true;
            view.AntiAliasing       = AntiAliasing::None;
            view.Upscaling          = UpscalingSettings {};
            view.DynamicResolution  = {};
            view.DebugMode          = SceneViewMode::Lit;
        }
        if (pass.Settings.Output.IsValid())
        {
            auto asset         = assets->GetAssetManager().GetLoaded<TextureAsset>(pass.Settings.Output);
            view.LinearCapture = asset && asset->Resident().RenderTexture &&
                                 asset->Resident().RenderTexture->Format == RenderTextureFormat::RGBA16F;
        }
        else if (pass.Settings.Clear == CameraClear::Nothing)
        {
            image->Resize(view.Viewport);
            ComposeCamera(target,
                          image->GetColors().front(),
                          image->GetDepth(),
                          rect,
                          CameraClear::Colour,
                          true,
                          false,
                          false,
                          &timing,
                          composition);
            view.PreserveCameraDepth = true;
        }
        auto result = RenderSingle(world, view, *image);
        result.View.SharedCameraWork.reset();
        if (!result.Complete)
        {
            work->Shadows.clear();
            work->LightLists.clear();
        }
        merge(result);
        simulated = true;
        passes += result.CameraPasses + 1;
        times.emplace_back(pass.Name, result.FrameStats.TotalMilliseconds);
        return result;
    };

    // Finish all camera reads before publishing any output. Mutual views and
    // self-sampling both see the previous frame without a dependency walk.
    struct Capture
    {
        AssetID           Output;
        uint64_t          Requests;
        const CameraPass* Pass;
        glm::uvec4        Rect;
        bool              Linear;
    };
    std::vector<Capture> pending;
    bool                 complete = true;
    if (assets && std::any_of(cameras.begin(), cameras.end(), [](const CameraPass& pass) {
            return pass.Settings.Output.IsValid();
        }))
    {
        world.SetAssetManager(&assets->GetAssetManager());
        world.Synchronize(input.UpdatePrefabs);
        std::map<AssetID, bool> demand;
        for (const auto& pass : cameras)
            if (pass.Settings.Output.IsValid())
                demand.emplace(pass.Settings.Output, false);
        auto use = [&](AssetID id) {
            auto found = demand.find(id);
            if (found != demand.end())
                found->second = true;
        };
        auto material = [&](AssetID id) {
            if (!id.IsValid())
                return;
            if (auto source = assets->GetAssetManager().Request<MaterialDataAsset>(id); source.IsReady())
                for (const auto& texture : source.Asset->GetData().Textures)
                    use(texture.Texture);
        };
        auto widgets = [&](const auto& self, const std::vector<UIRuntimeWidget>& items) -> void {
            for (const auto& item : items)
                if (item.Visible)
                {
                    use(item.PictureID);
                    use(item.VisualTexture);
                    material(item.Material());
                    self(self, item.Children);
                }
        };
        // Follow visible monitors to their producers. Each camera is visited once,
        // so a feedback cycle stops at the already scheduled view.
        std::unordered_set<UUID> visited;
        bool                     more = true;
        while (more)
        {
            more = false;
            for (const auto& pass : cameras)
            {
                const auto output = pass.Settings.Output;
                auto       extent = size;
                if (output.IsValid())
                {
                    const auto texture = assets->GetAssetManager().Request<TextureAsset>(output);
                    if (!texture.IsReady() || !texture.Asset->Resident().RenderTexture)
                        continue;
                    const auto& spec = *texture.Asset->Resident().RenderTexture;
                    if (spec.OnlyWhenVisible && !demand[output] && !texture.Asset->UpdateRequests())
                        continue;
                    extent = {spec.Width, spec.Height};
                }
                if (!visited.insert(pass.EntityID).second)
                    continue;
                const auto rect = pass.Pixels(extent);
                if (!rect.z || !rect.w)
                    continue;
                more                      = true;
                auto visible              = input;
                visible.Scene.sceneCamera = pass.CameraFor({rect.z, rect.w});
                visible.RenderLayers      = pass.Settings.RenderLayers;
                visible.Viewport          = {rect.z, rect.w};
                auto        hidden        = world.ResolveVisibility(visible);
                const auto& eye           = visible.Scene.sceneCamera;
                auto        vp            = eye.camera.GetProjectionMatrix() * eye.viewMatrix;
                Frustum     frustum(
                    DeviceProjection(eye.camera.GetProjectionMatrix(), m_Device->GetCoordinateConventions()) *
                    eye.viewMatrix);
                for (const auto& draw : world.CollectDraws(0, hidden))
                    if (!draw.WorldBounds.IsValid() || frustum.Intersects(draw.WorldBounds))
                        material(draw.Material);
                world.CollectRibbons(visible, hidden);
                for (const auto& ribbon : visible.Ribbons)
                    if (!ribbon.Particle &&
                        (!ribbon.Draw.HasWorldBounds || frustum.Intersects(ribbon.Draw.WorldBounds)))
                        material(ribbon.Draw.Material);
                if (auto* effects = world.GetVfxWorld())
                    for (const auto& [id, instance] : effects->Instances())
                    {
                        if (hidden.count(id))
                            continue;
                        for (const auto& emitter : instance->Emitters())
                        {
                            const auto bounds = instance->ParticleBounds(emitter);
                            if (!emitter.Failure.empty() || emitter.HiddenByDistance ||
                                (bounds.IsValid() && !frustum.Intersects(bounds)))
                                continue;
                            for (const auto& [name, value] : instance->Parameters())
                                if (value.Kind == Vfx::Type::Texture)
                                    use(value.Texture);
                            for (const auto& renderer : emitter.Compiled->Settings.Renderers)
                            {
                                material(instance->MaterialFor(renderer.Material));
                                for (const auto& entry : renderer.Meshes)
                                    if (auto mesh = assets->GetMesh(entry.Mesh, false))
                                        for (const auto& section : mesh->Sections)
                                        {
                                            const auto slot  = section.MaterialSlot;
                                            const auto found = entry.MaterialOverrides.find(slot);
                                            material(
                                                instance->MaterialFor(found != entry.MaterialOverrides.end() ?
                                                                          found->second :
                                                                      slot < mesh->MaterialSlots.size() ?
                                                                          mesh->MaterialSlots[slot].DefaultMaterial :
                                                                          mesh->Material));
                                        }
                            }
                        }
                    }
                world.CollectLights(visible.Scene, hidden);
                for (const auto& light : visible.Scene.spotLights)
                    use(light.Cookie);
                for (const auto& light : visible.Scene.areaLights)
                    use(light.SourceTexture);
                if (input.ExtractWorldUI)
                    for (const auto& ui : world.CollectUIs(eye, hidden))
                        if ((ui.Screen && !output.IsValid()) || (!ui.Screen && frustum.Intersects(ui.WorldBounds)))
                            widgets(widgets, ui.Instance->Widgets());
                // Tile extraction needs this camera's projection and layer exclusions.
                std::vector<ViewSprite>     sprites;
                std::vector<ViewSpriteMask> masks;
                world.CollectSprites(sprites, hidden, assets.get(), false, nullptr, &masks, &visible);
                for (auto& mask : masks)
                    sprites.push_back(std::move(mask.Sprite));
                for (auto& sprite : sprites)
                {
                    PlaceSprite(sprite, visible);
                    if (hidden.count(sprite.LayerOwner) || sprite.Color.a <= 0)
                        continue;
                    unsigned outside = 63u;
                    if (sprite.Deformation)
                        outside =
                            !frustum.Intersects(sprite.Deformation->ConservativeBounds().Transformed(sprite.Transform));
                    else
                        for (float x : {-.5f, .5f})
                            for (float y : {-.5f, .5f})
                            {
                                const auto p = vp * sprite.Transform * glm::vec4(x, y, 0, 1);
                                outside &= (p.x < -p.w) | ((p.x > p.w) << 1) | ((p.y < -p.w) << 2) |
                                           ((p.y > p.w) << 3) | ((p.z < -p.w) << 4) | ((p.z > p.w) << 5);
                            }
                    if (!outside)
                    {
                        use(sprite.TextureAsset);
                        for (auto map : sprite.Maps)
                            use(map);
                        material(sprite.Material);
                    }
                }
            }
        }
        for (const auto& [id, visible] : demand)
            assets->SetCameraDemand(id, visible);
    }
    if (assets)
        for (const auto& pass : cameras)
        {
            const auto id = pass.Settings.Output;
            glm::uvec2 extent;
            uint64_t   requests;
            if (!id.IsValid() || !assets->CameraDue(id, frame, time, extent, requests))
                continue;
            auto rect = pass.Pixels(extent);
            if (!rect.z || !rect.w)
                continue;
            auto captured = render(pass, rect);
            if (!captured.Complete)
            {
                complete = false;
                continue;
            }
            pending.push_back({id, requests, &pass, rect, captured.View.LinearResult});
        }
    for (auto& capture : pending)
        if (auto texture = assets->GetTextureResource(capture.Output))
        {
            ComposeCamera(*targets.at(uint64_t(capture.Pass->EntityID)),
                          texture,
                          {},
                          capture.Rect,
                          capture.Pass->Settings.Clear,
                          false,
                          capture.Linear,
                          false,
                          &timing,
                          composition);
            assets->CameraComplete(capture.Output, frame, time, capture.Requests);
        }

    const auto screenCount = std::count_if(
        cameras.begin(), cameras.end(), [](const CameraPass& pass) { return !pass.Settings.Output.IsValid(); });
    if (screenCount == 1)
        for (const auto& pass : cameras)
            if (direct(pass))
            {
                targets.erase(uint64_t(pass.EntityID));
                auto view              = input;
                view.ReadOnlyParticles = simulated;
                view.SharedCameraWork  = work;
                auto result            = RenderSingle(world, view, target);
                times.emplace_back(pass.Name, result.FrameStats.TotalMilliseconds);
                result.CameraMilliseconds = std::move(times);
                result.CameraPasses += passes - 1;
                result.View.SharedCameraWork.reset();
                merge(result);
                result.MissingAssets = std::move(missing);
                profile(result);
                result.Complete &= complete;
                return result;
            }
    target.m_MaterialPixels.reset();
    target.m_PixelSprites.reset();
    target.Resize(size);
    std::unique_ptr<ViewTarget> excluded;
    auto                        commands = m_Device->CreateCommandList();
    if (mixed)
    {
        excluded = std::make_unique<ViewTarget>(m_Device);
        excluded->Resize(size);
        auto clear                      = excluded->Target(RenderHardware::LoadOp::Clear);
        clear.Colors.front().ClearColor = {0, 0, 0, 0};
        commands->BeginRendering(clear);
        commands->EndRendering();
    }
    commands->BeginRendering(target.Target(RenderHardware::LoadOp::Clear));
    commands->EndRendering();
    submit(commands);
    RenderResult result;
    auto         finish = [&](bool effects) {
        RenderView view        = input;
        view.Assets            = assets;
        view.GameCameras       = false;
        view.PostOnly          = true;
        view.DeferScreen       = false;
        if (input.DeferScreen)
            view.UIs.clear();
        view.ReadOnlyParticles = true;
        view.ExtractWorld      = false;
        view.DrawEnvironment   = false;
        view.AntiAliasing      = AntiAliasing::None;
        view.DebugMode         = SceneViewMode::Lit;
        view.SkipPostEffects   = !effects;
        if (effects && mixed)
        {
            view.Fade = {};
            view.UIs.clear();
        }
        else if (input.ExtractWorldUI && !input.DeferScreen)
        {
            auto screens = world.CollectUIs(view.Scene.sceneCamera);
            for (auto& ui : screens)
                if (ui.Screen)
                    view.UIs.push_back(std::move(ui));
        }
        if (!effects && view.UIs.empty() && view.Fade.a <= 0)
            return;
        auto processed = RenderSingle(world, view, target);
        merge(processed);
        complete &= processed.Complete;
        passes += processed.CameraPasses;
    };
    // The whole picture owns one frame, even when effects and HUD need separate passes.
    target.NextFrameNumber();
    for (const auto& pass : cameras)
    {
        if (pass.Settings.Output.IsValid())
            continue;
        const auto rect = pass.Pixels(size);
        if (!rect.z || !rect.w)
            continue;
        result = render(pass, rect);
        complete &= result.Complete;
        auto& image = *targets.at(uint64_t(pass.EntityID));
        // Keep the opt-out contribution separate. Later participating layers erase
        // its coverage in draw order, including fractional coverage at edges.
        if (excluded)
        {
            ComposeCamera(image,
                          excluded->GetColors().front(),
                          target.GetDepth(),
                          rect,
                          pass.Settings.Clear,
                          false,
                          false,
                          pass.Settings.PostEffects,
                          &timing,
                          composition);
            ++passes;
        }
        if (!excluded || pass.Settings.PostEffects)
            ComposeCamera(image,
                          target.GetColors().front(),
                          target.GetDepth(),
                          rect,
                          pass.Settings.Clear,
                          false,
                          false,
                          false,
                          &timing,
                          composition);
        if (image.m_MaterialPixels)
            ComposeCamera(*image.m_MaterialPixels,
                          target.GetColors().front(),
                          target.GetDepth(),
                          rect,
                          CameraClear::Nothing,
                          false,
                          false,
                          false,
                          &timing,
                          composition);
        if (input.SeparatePixelSprites && image.m_PixelSprites)
            ComposeCamera(*image.m_PixelSprites,
                          target.GetColors().front(),
                          {},
                          rect,
                          CameraClear::Depth,
                          false,
                          false,
                          false,
                          &timing,
                          composition);
    }
    if (screenCount)
        finish(sharedPost);
    if (excluded)
    {
        ComposeCamera(*excluded,
                      target.GetColors().front(),
                      {},
                      {0, 0, size.x, size.y},
                      CameraClear::Depth,
                      false,
                      false,
                      false,
                      &timing,
                      composition);
        ++passes;
        finish(false);
    }
    result.FrameStats.Frame      = target.GetFrameNumber();
    result.MissingAssets         = std::move(missing);
    result.Complete              = complete;
    result.CameraMilliseconds    = std::move(times);
    result.CameraPasses          = passes;
    profile(result);
    return result;
}
