// Asset references cross the ABI as two integers, independent of native class layout.
struct RenderAsset
{
    uint64_t Source, Local;
};

template<class T>
bool TransferRenderValue(T& current, void* data, bool write)
{
    if constexpr (std::is_same_v<T, UUID>)
    {
        uint64_t value = current;
        if (!TransferRenderValue(value, data, write))
            return false;
        current = UUID(value);
    }
    else if constexpr (std::is_same_v<T, AssetID>)
    {
        RenderAsset value {current.GetSourceID().GetUUID(), current.GetLocalID()};
        if (!write)
        {
            std::memcpy(data, &value, sizeof(value));
            return false;
        }
        std::memcpy(&value, data, sizeof(value));
        if (value.Source == uint64_t(current.GetSourceID().GetUUID()) && value.Local == current.GetLocalID())
            return false;
        auto next = AssetID(SourceAssetID::FromString(fmt::format("{:016x}", value.Source)), value.Local);
        if (next == current)
            return false;
        current = next;
    }
    else
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (!write)
        {
            std::memcpy(data, &current, sizeof(T));
            return false;
        }
        T next {};
        std::memcpy(&next, data, sizeof(T));
        if (next == current)
            return false;
        current = next;
    }
    return true;
}

template<class T, class F>
bool RenderMember(Entity e, void* data, bool write, F member)
{
    auto value = member(e.GetComponent<T>());
    if (TransferRenderValue(value, data, write))
        e.PatchComponent<T>([&](auto& component) {
            // A unit edit preserves luminance, just as in the light inspector.
            if constexpr (std::is_same_v<decltype(value), LightUnit>)
            {
                float angle = PointSolidAngle();
                if constexpr (std::is_same_v<T, SpotLightComponent>)
                    angle = SpotSolidAngle(component.InnerConeAngle, component.OuterConeAngle);
                component.Intensity = FromCandela(ToCandela(component.Intensity, component.Unit, angle), value, angle);
            }
            else if constexpr (std::is_same_v<decltype(value), AreaLightUnit>)
            {
                float area     = AreaLightArea(component.Shape, component.Width, component.Height, component.Radius);
                float radiance = AreaLightRadiance(component.Intensity, component.Unit, area, component.TwoSided);
                component.Intensity =
                    value == AreaLightUnit::Nits ? radiance : radiance * LightPi * area * (component.TwoSided ? 2 : 1);
            }
            member(component) = value;
        });
    return true;
}

template<class T>
bool MaterialSlot(Scene& scene, Entity e, uint32_t field, void* data, bool write, size_t index)
{
    auto& slots = e.GetComponent<T>().Materials;
    auto  mesh  = scene.ResolveMesh(e);
    auto  count = slots.size();
    if (mesh)
        count = (std::max)(count, mesh->GetMaterialSlots().size());
    if constexpr (std::is_same_v<T, EditableMeshComponent>)
        count = (std::max)(count, MaterialSlotCount(e.GetComponent<T>()));
    if (field == 90)
    {
        *static_cast<int*>(data) = int(count);
        return true;
    }
    if (index >= count)
        return false;
    AssetID material = index < slots.size() ? slots[index] : AssetID {};
    if (!material.IsValid() && mesh && index < mesh->GetMaterialSlots().size())
        material = mesh->GetMaterialSlots()[index].DefaultMaterial;
    if (TransferRenderValue(material, data, write))
        e.PatchComponent<T>([&](auto& component) {
            if (component.Materials.size() <= index)
                component.Materials.resize(index + 1);
            component.Materials[index] = material;
        });
    return true;
}

bool CameraPoint(Scene& scene, Entity e, uint32_t field, void* data)
{
    auto pixels = scene.GetUIViewport().Pixels();
    if (pixels == glm::vec2(1))
        pixels = glm::vec2(scene.GetViewportSize());
    if (pixels.x <= 0 || pixels.y <= 0)
        return false;
    auto            transform = scene.GetWorldTransform(e);
    const auto&     settings  = e.GetComponent<CameraComponent>();
    const auto      rect      = settings.Rectangle;
    const auto      layout    = LayoutPicture(scene.GetPicture(), glm::uvec2(pixels));
    const auto      area      = CameraPass {e.GetUUID(), {}, settings, transform}.Pixels(layout.Size);
    const auto      offset    = layout.ToWindow(glm::vec2(area));
    pixels                    = glm::vec2(area.z, area.w) * layout.Scale();
    if (!(pixels.x > 0 && pixels.y > 0))
        return false;
    auto camera = settings.SceneCamera;
    if (!settings.FixedAspectRatio && (rect != glm::vec4(0, 0, 1, 1) || scene.GetPicture().Mode != PictureMode::Window))
        camera.SetViewportSize(area.z, area.w);
    if (scene.GetPicture().SnapCamera)
    {
        RenderCamera presented {camera, glm::inverse(transform), glm::vec3(transform[3]), e.GetUUID()};
        PresentedCamera(presented, scene.GetPicture(), CameraLayout(layout, area));
        transform = glm::inverse(presented.viewMatrix);
    }
    const auto  projection = camera.GetProjectionMatrix();
    const auto view = glm::inverse(transform);
    const float metres = glm::length(glm::vec3(transform[2]));
    glm::vec3 point;
    std::memcpy(&point, data, sizeof(point));
    if (field == 92 || field == 93)
    {
        auto uv = (glm::vec2(point) - offset) / pixels;
        // Ray endpoints use clip depth. Public conversions use signed axial distance.
        auto clip = projection * glm::vec4(0, 0, -point.z / metres, 1);
        if (field == 93)
            clip = glm::vec4(0, 0, point.z, 1);
        clip.x = (2 * uv.x - 1) * clip.w;
        clip.y = (1 - 2 * uv.y) * clip.w;
        auto world = transform * (glm::inverse(projection) * clip);
        point      = glm::vec3(world) / world.w;
    }
    else
    {
        auto local = view * glm::vec4(point, 1);
        auto clip = projection * local;
        point     = glm::vec3(clip) / clip.w;
        auto uv   = glm::vec2(.5f + .5f * point.x, .5f - .5f * point.y);
        point      = glm::vec3(field == 91 ? uv : offset + uv * pixels, -local.z * metres);
    }
    std::memcpy(data, &point, sizeof(point));
    return true;
}

#define RENDER_FIELD(ID, MEMBER) \
    case ID: \
        return RenderMember<Native>(e, data, write, [](auto& c) -> auto& { return c.MEMBER; })

template<class Native>
bool LightField(Entity e, uint32_t field, void* data, bool write)
{
    switch (field)
    {
        RENDER_FIELD(1, Color);
        RENDER_FIELD(2, Intensity);
        RENDER_FIELD(3, UseTemperature);
        RENDER_FIELD(4, Temperature);
        RENDER_FIELD(5, DiffuseScale);
        RENDER_FIELD(6, SpecularScale);
        RENDER_FIELD(7, VolumetricScattering);
        RENDER_FIELD(8, Shadows.Enabled);
        RENDER_FIELD(9, Shadows.Resolution);
        RENDER_FIELD(10, Shadows.ConstantBias);
        RENDER_FIELD(11, Shadows.SlopeBias);
        RENDER_FIELD(12, Shadows.NormalOffset);
        RENDER_FIELD(13, Shadows.Filter);
        RENDER_FIELD(14, Shadows.AngularRadius);
        RENDER_FIELD(15, Shadows.SourceRadius);
        RENDER_FIELD(16, Shadows.Cascades);
        RENDER_FIELD(17, Shadows.Lambda);
        RENDER_FIELD(18, Shadows.MaxDistance);
        RENDER_FIELD(19, Shadows.Blend);
        RENDER_FIELD(20, Shadows.Method);
        RENDER_FIELD(22, RenderLayers);
        default:
            return false;
    }
}

template<class Native>
bool RibbonField(Entity e, uint32_t field, void* data, bool write, size_t index)
{
    if (!e.HasComponent<Native>())
        return false;
    auto& style = e.GetComponent<Native>();
    if constexpr (std::is_same_v<Native, TrailComponent>)
    {
        if (write && (field == 7 || field == 8))
        {
            bool next;
            std::memcpy(&next, data, sizeof(next));
            if ((field == 7 && !next) || (field == 8 && next != style.WorldSpace))
                style.Recording = false;
        }
        switch (field)
        {
            RENDER_FIELD(15, Lifetime);
            RENDER_FIELD(16, MinimumDistance);
            RENDER_FIELD(17, BreakDistance);
            case 18:
                style.History.clear();
                style.Recording = false;
                return true;
        }
    }
    else
    {
        switch (field)
        {
            RENDER_FIELD(19, Closed);
            case 20: {
                int count = int(style.Points.size());
                if (TransferRenderValue(count, data, write))
                {
                    if (count < 0)
                        return false;
                    e.PatchComponent<Native>([&](auto& line) { line.Points.resize(count); });
                }
                return true;
            }
            case 21:
                return index < style.Points.size() &&
                       RenderMember<Native>(e, data, write, [&](auto& line) -> auto& { return line.Points[index]; });
        }
    }
    switch (field)
    {
        RENDER_FIELD(1, Color);
        RENDER_FIELD(2, EndColor);
        RENDER_FIELD(3, Width);
        RENDER_FIELD(4, EndWidth);
        RENDER_FIELD(5, SortingOrder);
        RENDER_FIELD(6, TextureMode);
        RENDER_FIELD(7, Emitting);
        RENDER_FIELD(8, WorldSpace);
        RENDER_FIELD(9, Flat);
        RENDER_FIELD(10, RoundCorners);
        RENDER_FIELD(11, RoundEnds);
        RENDER_FIELD(12, Lit);
        RENDER_FIELD(13, CastShadows);
        RENDER_FIELD(14, Material);
        RENDER_FIELD(22, SortingLayer);
        RENDER_FIELD(23, MaskInteraction);
        default:
            return false;
    }
}

#include "Kans3D/Script/Scene/ScriptSettings.inl"

bool RenderProperty(Scene& scene, Entity e, uint64_t key, void* data, int index)
{
    const bool write = index < 0;
    if (write)
        index = ~index;
    const auto field = uint32_t(key);
    if (!data || ((key >> 32) && !e))
        return false;

    switch (key >> 32)
    {
#include "Kans3D/Script/Scene/ScriptSettingRows.inl"
#include "ScriptTiles.inl"
        case uint32_t(Scripting::ComponentType::LineComponent):
            return RibbonField<LineComponent>(e, field, data, write, index);
        case uint32_t(Scripting::ComponentType::TrailComponent):
            return RibbonField<TrailComponent>(e, field, data, write, index);
        case uint32_t(Scripting::ComponentType::DirLightComponent): {
            using Native = DirLightComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field <= 20 || field == 22)
                return LightField<Native>(e, field, data, write);
            switch (field)
            {
                RENDER_FIELD(21, VolumetricShadow);
                RENDER_FIELD(40, Direction);
                RENDER_FIELD(41, ContactShadows.Enabled);
                RENDER_FIELD(42, ContactShadows.Length);
                RENDER_FIELD(43, ContactShadows.Thickness);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::PointLightComponent): {
            using Native = PointLightComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field <= 20 || field == 22)
                return LightField<Native>(e, field, data, write);
            switch (field)
            {
                RENDER_FIELD(21, VolumetricShadow);
                RENDER_FIELD(40, Range);
                RENDER_FIELD(41, Unit);
                RENDER_FIELD(42, ContactShadows.Enabled);
                RENDER_FIELD(43, ContactShadows.Length);
                RENDER_FIELD(44, ContactShadows.Thickness);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::SpotLightComponent): {
            using Native = SpotLightComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field <= 20 || field == 22)
                return LightField<Native>(e, field, data, write);
            switch (field)
            {
                RENDER_FIELD(21, VolumetricShadow);
                case 40:
                case 41: {
                    const auto& spot = e.GetComponent<Native>();
                    float value = field == 40 ? spot.InnerConeAngle : spot.OuterConeAngle;
                    if (TransferRenderValue(value, data, write))
                    {
                        float outer = field == 41 ? value : spot.OuterConeAngle;
                        float inner = (std::min)(field == 40 ? value : spot.InnerConeAngle, outer);
                        if (inner != spot.InnerConeAngle || outer != spot.OuterConeAngle)
                            e.PatchComponent<Native>([&](auto& c) {
                                c.InnerConeAngle = inner;
                                c.OuterConeAngle = outer;
                            });
                    }
                    return true;
                }
                RENDER_FIELD(42, Cookie);
                RENDER_FIELD(43, CookieRotation);
                RENDER_FIELD(44, CookieScale);
                RENDER_FIELD(45, Beam.Enabled);
                RENDER_FIELD(46, Beam.Intensity);
                RENDER_FIELD(47, Beam.Length);
                RENDER_FIELD(48, Beam.StartFade);
                RENDER_FIELD(49, Beam.EndFade);
                RENDER_FIELD(50, Beam.UseShadow);
                RENDER_FIELD(51, Beam.UseCookie);
                RENDER_FIELD(52, Beam.Samples);
                RENDER_FIELD(53, Range);
                RENDER_FIELD(54, Unit);
                RENDER_FIELD(55, ContactShadows.Enabled);
                RENDER_FIELD(56, ContactShadows.Length);
                RENDER_FIELD(57, ContactShadows.Thickness);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::AreaLightComponent): {
            using Native = AreaLightComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field <= 20 || field == 22)
                return LightField<Native>(e, field, data, write);
            switch (field)
            {
                RENDER_FIELD(40, Shape);
                RENDER_FIELD(41, Unit);
                RENDER_FIELD(42, Width);
                RENDER_FIELD(43, Height);
                RENDER_FIELD(44, Radius);
                RENDER_FIELD(45, Range);
                RENDER_FIELD(46, TwoSided);
                RENDER_FIELD(47, SourceTexture);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::MeshComponent): {
            if (field == 92)
            {
                auto bounds = scene.GetWorldBounds(e);
                static_assert(sizeof(bounds) == 24);
                std::memcpy(data, &bounds, sizeof(bounds));
                return true;
            }
            if (e.HasComponent<EditableMeshComponent>())
            {
                using Native = EditableMeshComponent;
                if (field == 90 || field == 91)
                    return MaterialSlot<Native>(scene, e, field, data, write, index);
                switch (field)
                {
                    RENDER_FIELD(1, Visible);
                    RENDER_FIELD(2, CastShadows);
                    RENDER_FIELD(3, ReceiveShadows);
                    RENDER_FIELD(4, RenderCustomDepth);
                    RENDER_FIELD(5, CustomStencil);
                    default:
                        return false;
                }
            }
            using Native = MeshComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field == 90 || field == 91)
                return MaterialSlot<Native>(scene, e, field, data, write, index);
            switch (field)
            {
                RENDER_FIELD(1, Visible);
                RENDER_FIELD(2, CastShadows);
                RENDER_FIELD(3, ReceiveShadows);
                RENDER_FIELD(4, RenderCustomDepth);
                RENDER_FIELD(5, CustomStencil);
                RENDER_FIELD(6, Mesh);
                RENDER_FIELD(7, CullScreenSize);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::VideoPlayerComponent): {
            using Native = VideoPlayerComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Clip);
                RENDER_FIELD(2, Target);
                RENDER_FIELD(3, Loop);
                RENDER_FIELD(4, Speed);
                RENDER_FIELD(5, PlayOnStart);
                RENDER_FIELD(6, EndBehavior);
                RENDER_FIELD(7, ClockSource);
                RENDER_FIELD(8, ClockEntity);
                RENDER_FIELD(9, Offset);
                case 90:
                    *static_cast<bool*>(data) = scene.PlayVideo(e);
                    return true;
                case 91:
                    scene.PauseVideo(e);
                    return true;
                case 92:
                    scene.StopVideo(e);
                    return true;
                case 93:
                    scene.SeekVideo(e, *static_cast<double*>(data));
                    return true;
                case 94:
                    *static_cast<bool*>(data) = scene.GetVideoState(e).Playing;
                    return true;
                case 95:
                    *static_cast<double*>(data) = scene.GetVideoState(e).Time;
                    return true;
                case 96:
                    *static_cast<double*>(data) = scene.GetVideoState(e).Duration;
                    return true;
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::VolumeComponent): {
            using Native = VolumeComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Profile);
                RENDER_FIELD(2, Shape);
                RENDER_FIELD(3, HalfExtents);
                RENDER_FIELD(4, Radius);
                RENDER_FIELD(5, BlendDistance);
                RENDER_FIELD(6, Priority);
                RENDER_FIELD(7, Weight);
                RENDER_FIELD(8, Enabled);
                RENDER_FIELD(9, CaptureOcclusion);
                RENDER_FIELD(10, CaptureResolution);
                RENDER_FIELD(11, CaptureDirection);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::ReflectionProbeComponent): {
            using Native = ReflectionProbeComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field == 90)
            {
                scene.GetRenderWorld().RefreshReflectionProbe(e.GetUUID());
                return true;
            }
            switch (field)
            {
                RENDER_FIELD(1, Mode);
                RENDER_FIELD(2, Shape);
                RENDER_FIELD(3, Extents);
                RENDER_FIELD(4, Radius);
                RENDER_FIELD(5, BlendDistance);
                RENDER_FIELD(6, BoxProjection);
                RENDER_FIELD(7, SeparateProjection);
                RENDER_FIELD(8, ProjectionExtents);
                RENDER_FIELD(9, ProjectionOffset);
                RENDER_FIELD(10, CaptureOffset);
                RENDER_FIELD(11, Importance);
                RENDER_FIELD(12, Intensity);
                RENDER_FIELD(13, Resolution);
                RENDER_FIELD(14, CaptureNearClip);
                RENDER_FIELD(15, RefreshMode);
                RENDER_FIELD(16, TimeSlicing);
                RENDER_FIELD(17, Custom);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::IrradianceVolumeComponent): {
            using Native = IrradianceVolumeComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Mode);
                RENDER_FIELD(2, Extents);
                RENDER_FIELD(3, ProbeSpacing);
                RENDER_FIELD(4, BlendDistance);
                RENDER_FIELD(5, Importance);
                RENDER_FIELD(6, Intensity);
                RENDER_FIELD(7, NormalBias);
                RENDER_FIELD(8, ViewBias);
                RENDER_FIELD(9, SHOrder);
                RENDER_FIELD(10, CaptureResolution);
                RENDER_FIELD(11, ValidityThreshold);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::TransformComponent): {
            using Native = TransformComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, RenderLayers);
                RENDER_FIELD(2, CastWhenHidden);
                case 4: {
                    auto layer = SortingLayerValue(e);
                    if (TransferRenderValue(layer, data, write))
                        SortingLayerValue(e, &layer);
                    return true;
                }
                case 5: {
                    int order = ReadSortingOrder(e);
                    if (TransferRenderValue(order, data, write))
                        WriteSortingOrder(e, order);
                    return true;
                }
                case 6: {
                    auto mode = SortingInteraction(e);
                    if (TransferRenderValue(mode, data, write))
                        SortingInteraction(e, &mode);
                    return true;
                }
                case 7: {
                    bool group = e.HasComponent<SortingGroupComponent>() || e.GetComponent<Native>().SortingGroup;
                    if (TransferRenderValue(group, data, write))
                        SetSortingGroup(e, group);
                    return true;
                }
                case 8: {
                    if (e.HasComponent<SpriteRendererComponent>())
                        return RenderMember<SpriteRendererComponent>(e, data, write, [](auto& c) -> auto& { return c.SortByCentre; });
                    return RenderMember<Native>(e, data, write, [](auto& c) -> auto& { return c.SortByCentre; });
                }
                case 3:
                    if (write)
                        return false;
                    *static_cast<uint32_t*>(data) = scene.EffectiveRenderLayers(e);
                    return true;
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::CameraComponent): {
            using Native = CameraComponent;
            if (!e.HasComponent<Native>())
                return false;
            if (field >= 90 && field <= 93)
                return CameraPoint(scene, e, field, data);
#define CAMERA_FIELD(ID, M) \
    case ID: { \
        auto value = e.GetComponent<Native>().SceneCamera.Get##M(); \
        if (TransferRenderValue(value, data, write)) \
            e.PatchComponent<Native>([&](auto& c) { c.SceneCamera.Set##M(value); }); \
        return true; \
    }
            switch (field)
            {
                RENDER_FIELD(1, Primary);
                RENDER_FIELD(2, FixedAspectRatio);
                CAMERA_FIELD(3, ProjectionType);
                CAMERA_FIELD(4, PerspectiveVerticalFOV);
                CAMERA_FIELD(5, OrthographicSize);
                CAMERA_FIELD(6, PerspectiveNearClip);
                CAMERA_FIELD(7, PerspectiveFarClip);
                CAMERA_FIELD(8, OrthographicNearClip);
                CAMERA_FIELD(9, OrthographicFarClip);
                CAMERA_FIELD(10, AspectRatio);
                RENDER_FIELD(11, RenderLayers);
                RENDER_FIELD(12, Order);
                RENDER_FIELD(13, Clear);
                RENDER_FIELD(14, ClearColour);
                RENDER_FIELD(15, Rectangle);
                RENDER_FIELD(16, Output);
                RENDER_FIELD(17, PostEffects);
                RENDER_FIELD(18, FullQuality);
                case 19: {
                    auto& camera = e.GetComponent<Native>();
                    bool  draw   = camera.Draw.value_or(camera.Output.IsValid() || e == scene.GetCameraEntity());
                    if (TransferRenderValue(draw, data, write))
                        e.PatchComponent<Native>([&](auto& c) { c.Draw = draw; });
                    return true;
                }
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::TextComponent): {
            using Native = TextComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Font);
                RENDER_FIELD(2, Size);
                RENDER_FIELD(3, BoxHeight);
                RENDER_FIELD(4, LineSpacing);
                RENDER_FIELD(5, LetterSpacing);
                RENDER_FIELD(6, Overflow);
                RENDER_FIELD(7, AlwaysOnTop);
                RENDER_FIELD(8, DoubleSided);
                RENDER_FIELD(9, CastShadows);
                RENDER_FIELD(10, Lighting);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::Light2DComponent):
        case uint32_t(Scripting::ComponentType::ShadowCaster2DComponent): {
            auto collection = [&](auto& items, bool count) {
                if (count)
                {
                    int size = int(items.size());
                    if (TransferRenderValue(size, data, write))
                    {
                        if (size < 0)
                            return false;
                        items.resize(size);
                    }
                    return true;
                }
                if (size_t(index) >= items.size())
                    return false;
                TransferRenderValue(items[index], data, write);
                return true;
            };
            if ((key >> 32) == uint32_t(Scripting::ComponentType::ShadowCaster2DComponent))
            {
                using Native = ShadowCaster2DComponent;
                if (!e.HasComponent<Native>())
                    return false;
                switch (field)
                {
                    RENDER_FIELD(1, Shape);
                    RENDER_FIELD(2, SelfShadow);
                    case 20:
                    case 21:
                        return collection(e.GetComponent<Native>().Points, field == 20);
                    default:
                        return false;
                }
            }
            using Native = Light2DComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Shape);
                RENDER_FIELD(2, Color);
                RENDER_FIELD(3, Strength);
                RENDER_FIELD(4, Height);
                RENDER_FIELD(5, InnerRadius);
                RENDER_FIELD(6, Radius);
                RENDER_FIELD(7, InnerAngle);
                RENDER_FIELD(8, Angle);
                RENDER_FIELD(9, Falloff);
                RENDER_FIELD(10, Multiply);
                RENDER_FIELD(11, Sprite);
                RENDER_FIELD(12, ShadowStrength);
                RENDER_FIELD(13, Softness);
                RENDER_FIELD(14, Glow);
                RENDER_FIELD(15, GlowLayer);
                case 20:
                case 21:
                    return collection(e.GetComponent<Native>().Points, field == 20);
                case 22:
                case 23:
                    return collection(e.GetComponent<Native>().Layers, field == 22);
                case 24:
                case 25:
                    return collection(e.GetComponent<Native>().ShadowLayers, field == 24);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::SortingGroupComponent): {
            using Native = SortingGroupComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, SortingOrder);
                RENDER_FIELD(2, SortingLayer);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::SpriteMaskComponent): {
            using Native = SpriteMaskComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Sprite);
                RENDER_FIELD(2, MaskThreshold);
                RENDER_FIELD(3, MaskFrom);
                RENDER_FIELD(4, MaskTo);
                RENDER_FIELD(5, LimitMask);
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::SpriteAnimatorComponent): {
            using Native = SpriteAnimatorComponent;
            if (!e.HasComponent<Native>())
                return false;
            auto& a = e.GetComponent<Native>();
            switch (field)
            {
                case 1:
                    if (TransferRenderValue(a.Asset, data, write))
                    {
                        a.Player.reset();
                        a.Missing = {};
                    }
                    return true;
                case 2:
                    TransferRenderValue(a.Speed, data, write);
                    return true;
                case 3:
                    TransferRenderValue(a.Manual, data, write);
                    return true;
                case 4:
                    *static_cast<bool*>(data) = scene.SpriteAnimationReady(e);
                    return true;
            }
            if (!a.Player && field >= 5 && field <= 8 && scene.GetAssetManager() && a.Asset.IsValid())
            {
                auto loaded = scene.GetAssetManager()->Load<SpriteAnimation>(a.Asset);
                if (auto error = std::get_if<AssetError>(&loaded))
                {
                    if (Log::GetCoreLogger())
                        CORE_WARN("Sprite animation {}: {}", a.Asset.ToString(), error->Message);
                    return false;
                }
            }
            if (!a.Player && (field == 7 || field == 8) && !a.Asset.IsValid())
                return true;
            if (!scene.PrepareSpriteAnimator(e))
                return false;
            auto p = a.Player;
            switch (field)
            {
                case 5:
                case 6:
                    return p->Play(*static_cast<const char**>(data), field == 5, a.Speed < 0);
                case 7:
                    p->Playing = false;
                    ++p->Revision;
                    p->Clip     = nullptr;
                    p->Display  = {};
                    p->Finished = false;
                    return true;
                case 8:
                    p->Playing = false;
                    ++p->Revision;
                    return true;
                case 9:
                    scene.StepSpriteAnimator(e, *static_cast<double*>(data));
                    return true;
                case 10:
                    if (write)
                    {
                        auto frame = *static_cast<uint32_t*>(data);
                        if (!p->Clip || frame >= p->Clip->Frames.size())
                            return false;
                        p->Seek(frame);
                    }
                    else
                        *static_cast<int*>(data) = p->Clip ? int(p->Frame) : -1;
                    return true;
                case 11:
                    *static_cast<double*>(data) = p->Time();
                    return true;
                case 12:
                    *static_cast<bool*>(data) = p->Finished;
                    return true;
                case 13:
                    *static_cast<const char**>(data) = p->Clip ? p->Clip->Name.c_str() : "";
                    return true;
                case 14:
                    *static_cast<int*>(data) = int(p->Library->Animations.size());
                    return true;
                case 15:
                case 16: {
                    if (size_t(index) >= p->Library->Animations.size())
                        return false;
                    const auto& clip = p->Library->Animations[index];
                    if (field == 15)
                        *static_cast<const char**>(data) = clip.Name.c_str();
                    else
                        *static_cast<double*>(data) = clip.Length();
                    return true;
                }
                default:
                    return false;
            }
        }
        case uint32_t(Scripting::ComponentType::SpriteRendererComponent): {
            using Native = SpriteRendererComponent;
            if (!e.HasComponent<Native>())
                return false;
            switch (field)
            {
                RENDER_FIELD(1, Texture);
                RENDER_FIELD(2, TilingFactor);
                RENDER_FIELD(4, Material);
                RENDER_FIELD(5, Lighting);
                case 3:
                    // View extraction reads the current frame directly. No proxy rebuild.
                    if (write && scene.GetAssetManager())
                    {
                        RenderAsset handle;
                        std::memcpy(&handle, data, sizeof(handle));
                        e.GetComponent<Native>().Sprite =
                            scene.GetAssetManager()->FromHandle(handle.Source, handle.Local);
                    }
                    else
                        TransferRenderValue(e.GetComponent<Native>().Sprite, data, write);
                    return true;
                default:
                    return false;
            }
        }
        case 0: // Scene
        {
#define ENV_FIELD(ID, M) \
    case ID: { \
        const auto& current = scene.GetEnvironmentSettings(); \
        auto value = current.M; \
        if (TransferRenderValue(value, data, write)) { \
            auto settings = current; \
            settings.M = value; \
            scene.SetEnvironmentSettings(std::move(settings)); \
        } \
        return true; \
    }
#define POST_FIELD(ID, M) \
    case ID: { \
        const auto& current = scene.GetPostProcessSettings(); \
        auto value = current.M; \
        if (TransferRenderValue(value, data, write)) { \
            auto settings = current; \
            settings.M = value; \
            scene.SetPostProcessSettings(std::move(settings)); \
        } \
        return true; \
    }
            switch (field)
            {
                ENV_FIELD(1, BackgroundColor);
                ENV_FIELD(2, DiffuseIntensity);
                ENV_FIELD(3, SpecularIntensity);
                ENV_FIELD(4, Rotation);
                ENV_FIELD(5, SkyboxIntensity);
                ENV_FIELD(6, ShowSkybox);
                ENV_FIELD(7, Fog.Enabled);
                ENV_FIELD(8, Fog.Density);
                ENV_FIELD(9, Fog.HeightFalloff);
                ENV_FIELD(10, Fog.BaseHeight);
                ENV_FIELD(11, Fog.Albedo);
                ENV_FIELD(12, Fog.Extinction);
                ENV_FIELD(13, Fog.Anisotropy);
                ENV_FIELD(14, Fog.StartDistance);
                ENV_FIELD(15, Fog.VolumetricFogDistance);
                ENV_FIELD(16, Fog.HistoryWeight);
                ENV_FIELD(17, Fog.Noise);
                ENV_FIELD(18, Fog.FollowWind);
                ENV_FIELD(19, Fog.NoiseScale);
                ENV_FIELD(20, Fog.NoiseAmount);
                ENV_FIELD(21, Fog.NoiseScroll);
                POST_FIELD(22, Exposure.Mode);
                POST_FIELD(23, Exposure.ManualEV100);
                POST_FIELD(24, Exposure.Compensation);
                default:
                    return false;
            }
        }
        default:
            return false;
    }
#undef CAMERA_FIELD
#undef RENDER_FIELD
#undef ENV_FIELD
#undef POST_FIELD
}
