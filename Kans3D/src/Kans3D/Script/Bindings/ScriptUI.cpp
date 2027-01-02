#include "kspch.h"
#include "Kans3D/Tiles/TileSet.h"
#include "Kans3D/Physics/TwoD/PhysicsComponents2D.h"
#include "ScriptUI.h"
#include "Kans3D/UI/PictureCanvas.h"
#include "Kans3D/Renderer/Camera/PictureCamera.h"
#include <cmath>
#include <cstring>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Runtime/MaterialBindings.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Components/SortingOrder.h"
#include "Kans3D/UI/StringTable.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "ScriptInput.h"

namespace Kans::ScriptUI
{
    namespace
    {
        using Scripting::Value;
        using Scripting::WidgetAddress;
        struct Event
        {
            Scripting::UIEventData Data;
            std::string            Path, Key, Text, RowKey;
        };
        std::vector<Event> Pending, Frame;
        uint64_t           Seen = 0;
        Scene*             SceneContext() { return ScriptEngine::GetSceneContext(); }
        Entity             Resolve(uint64_t id)
        {
            auto s = SceneContext();
            return s ? s->GetEntityByUUID(id) : Entity {};
        }
        int Copy(const std::string& s, char* buffer, int capacity)
        {
            if (buffer && capacity > int(s.size()))
                std::memcpy(buffer, s.c_str(), s.size() + 1);
            return int(s.size() + 1);
        }
        AssetID Asset(const char* text)
        {
            const std::string s  = text ? text : "";
            auto              id = AssetID::FromString(s);
            if (!s.empty() && s != AssetID().ToString() && !id.IsValid())
                throw std::invalid_argument("Invalid asset handle");
            return id;
        }
        glm::vec2 Vec2(const Value& v) { return {v.X, v.Y}; }
        glm::vec4 Vec4(const Value& v) { return {v.X, v.Y, v.Z, v.W}; }
        void      Store(Value& v, glm::vec2 x)
        {
            v.X = x.x;
            v.Y = x.y;
        }
        void Store(Value& v, glm::vec4 x)
        {
            v.X = x.x;
            v.Y = x.y;
            v.Z = x.z;
            v.W = x.w;
        }
        bool Finite(const Value& v)
        {
            return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z) && std::isfinite(v.W);
        }
        Event Pack(const UITarget& t)
        {
            Event out;
            out.Data.Entity = t.Entity;
            out.Data.Screen = t.Screen;
            out.Path        = t.Path;
            out.Key         = t.Key;
            return out;
        }
        void Remember()
        {
            auto s = SceneContext();
            if (!s)
                return;
            for (const auto& e : s->UI().Events())
            {
                if (e.Sequence <= Seen)
                    continue;
                Seen               = e.Sequence;
                auto out           = Pack(e.Target);
                out.Data.Type      = int(e.Type);
                out.Data.PositionX = e.Position.x;
                out.Data.PositionY = e.Position.y;
                out.Data.DeltaX    = e.Delta.x;
                out.Data.DeltaY    = e.Delta.y;
                if (e.Value && !e.Value.IsNull())
                {
                    switch (e.WidgetType)
                    {
                        case UIWidgetType::Toggle:
                            out.Data.ValueKind       = 1;
                            out.Data.Payload.Integer = e.Value.as<bool>();
                            break;
                        case UIWidgetType::ListView:
                        case UIWidgetType::Dropdown:
                        case UIWidgetType::Tabs:
                            if (e.Type == UIEventType::Scrolled)
                            {
                                out.Data.ValueKind = 3;
                                Store(out.Data.Payload, UIVec2(e.Value));
                            }
                            else
                            {
                                out.Data.ValueKind       = e.Type == UIEventType::BindItem ? 6 : 5;
                                out.Data.Payload.Integer = e.Value.as<int>();
                                out.Text                 = e.RowPath;
                                out.RowKey               = e.RowKey;
                            }
                            break;
                        case UIWidgetType::ProgressBar:
                        case UIWidgetType::Slider:
                            out.Data.ValueKind = 2;
                            out.Data.Payload.X = e.Value.as<float>();
                            break;
                        case UIWidgetType::ScrollView:
                            out.Data.ValueKind = 3;
                            Store(out.Data.Payload, UIVec2(e.Value));
                            break;
                        case UIWidgetType::Image:
                        case UIWidgetType::Text:
                        case UIWidgetType::InputField:
                            out.Data.ValueKind = 4;
                            out.Text           = e.Value.as<std::string>();
                            break;
                        default:
                            break;
                    }
                }
                Pending.push_back(std::move(out));
            }
        }
        template<class T>
        int Add(Entity e)
        {
            if (!e.HasComponent<T>())
                e.AddComponent<T>();
            return 1;
        }
        int32_t KANS_SCRIPT_CALL AddComponent(uint64_t id, uint32_t type) noexcept
        {
            try
            {
                auto e = Resolve(id);
                if (!e)
                    return 0;
                switch (Scripting::ComponentType(type))
                {
                    case Scripting::ComponentType::CharacterControllerComponent:
                        return Add<CharacterControllerComponent>(e);
                    case Scripting::ComponentType::SpringBoneComponent:
                        return Add<SpringBoneComponent>(e);
                    case Scripting::ComponentType::AudioSourceComponent:
                        return Add<AudioSourceComponent>(e);
                    case Scripting::ComponentType::MusicSetPlayerComponent:
                        return Add<MusicSetPlayerComponent>(e);
                    case Scripting::ComponentType::ParticleSystemComponent:
                        return Add<ParticleSystemComponent>(e);
                    case Scripting::ComponentType::RagdollComponent:
                        return Add<RagdollComponent>(e);
                    case Scripting::ComponentType::VehicleComponent:
                        return Add<VehicleComponent>(e);
                    case Scripting::ComponentType::ForceFieldComponent:
                        return Add<ForceFieldComponent>(e);
                    case Scripting::ComponentType::WindZoneComponent:
                        return Add<WindZoneComponent>(e);
                    case Scripting::ComponentType::ClothComponent:
                        return Add<ClothComponent>(e);
                    case Scripting::ComponentType::MotionColliderComponent:
                        return Add<MotionColliderComponent>(e);
                    case Scripting::ComponentType::JointComponent:
                        return Add<JointComponent>(e);
                    case Scripting::ComponentType::RigidBodyComponent:
                        return Add<RigidBodyComponent>(e);
                    case Scripting::ComponentType::RigidBody2DComponent:
                        return Add<RigidBody2DComponent>(e);
                    case Scripting::ComponentType::BoxCollider2DComponent:
                        return Add<BoxCollider2DComponent>(e);
                    case Scripting::ComponentType::CircleCollider2DComponent:
                        return Add<CircleCollider2DComponent>(e);
                    case Scripting::ComponentType::CapsuleCollider2DComponent:
                        return Add<CapsuleCollider2DComponent>(e);
                    case Scripting::ComponentType::PolygonCollider2DComponent:
                        return Add<PolygonCollider2DComponent>(e);
                    case Scripting::ComponentType::EdgeCollider2DComponent:
                        return Add<EdgeCollider2DComponent>(e);
                    case Scripting::ComponentType::Area2DComponent:
                        return Add<Area2DComponent>(e);
                    case Scripting::ComponentType::Joint2DComponent:
                        return Add<Joint2DComponent>(e);
                    case Scripting::ComponentType::CharacterController2DComponent:
                        return Add<CharacterController2DComponent>(e);
                    case Scripting::ComponentType::BoxColliderComponent:
                        return Add<BoxColliderComponent>(e);
                    case Scripting::ComponentType::SphereColliderComponent:
                        return Add<SphereColliderComponent>(e);
                    case Scripting::ComponentType::CapsuleColliderComponent:
                        return Add<CapsuleColliderComponent>(e);
                    case Scripting::ComponentType::MeshColliderComponent:
                        return Add<MeshColliderComponent>(e);
                    case Scripting::ComponentType::AnimatorComponent:
                        return Add<AnimatorComponent>(e);
                    case Scripting::ComponentType::TransformComponent:
                        return Add<TransformComponent>(e);
                    case Scripting::ComponentType::DirLightComponent:
                        return Add<DirLightComponent>(e);
                    case Scripting::ComponentType::PointLightComponent:
                        return Add<PointLightComponent>(e);
                    case Scripting::ComponentType::SpotLightComponent:
                        return Add<SpotLightComponent>(e);
                    case Scripting::ComponentType::AreaLightComponent:
                        return Add<AreaLightComponent>(e);
                    case Scripting::ComponentType::MeshComponent:
                        return e.HasComponent<EditableMeshComponent>() ? 1 : Add<MeshComponent>(e);
                    case Scripting::ComponentType::VideoPlayerComponent:
                        return Add<VideoPlayerComponent>(e);
                    case Scripting::ComponentType::VolumeComponent:
                        return Add<VolumeComponent>(e);
                    case Scripting::ComponentType::ReflectionProbeComponent:
                        return Add<ReflectionProbeComponent>(e);
                    case Scripting::ComponentType::IrradianceVolumeComponent:
                        return Add<IrradianceVolumeComponent>(e);
                    case Scripting::ComponentType::FogVolumeComponent:
                        return Add<FogVolumeComponent>(e);
                    case Scripting::ComponentType::IKComponent:
                        return Add<IKComponent>(e);
                    case Scripting::ComponentType::ShapeKeysComponent:
                        return Add<ShapeKeysComponent>(e);
                    case Scripting::ComponentType::AimConstraintComponent:
                        return Add<AimConstraintComponent>(e);
                    case Scripting::ComponentType::MultiParentConstraintComponent:
                        return Add<MultiParentConstraintComponent>(e);
                    case Scripting::ComponentType::PoseDriverComponent:
                        return Add<PoseDriverComponent>(e);
                    case Scripting::ComponentType::SurfaceAnchorComponent:
                        return Add<SurfaceAnchorComponent>(e);
                    case Scripting::ComponentType::AudioListenerComponent:
                        return Add<AudioListenerComponent>(e);
                    case Scripting::ComponentType::AudioReverbZoneComponent:
                        return Add<AudioReverbZoneComponent>(e);
                    case Scripting::ComponentType::GeometryCacheComponent:
                        return Add<GeometryCacheComponent>(e);
                    case Scripting::ComponentType::MaterialParameterDriversComponent:
                        return Add<MaterialParameterDriversComponent>(e);
                    case Scripting::ComponentType::CameraComponent:
                        return Add<CameraComponent>(e);
                    case Scripting::ComponentType::ScriptComponent:
                        return Add<ScriptComponent>(e);
                    case Scripting::ComponentType::TimelinePlayerComponent:
                        return Add<TimelinePlayerComponent>(e);
                    case Scripting::ComponentType::TextComponent:
                        return Add<TextComponent>(e);
                    case Scripting::ComponentType::LineComponent:
                        return Add<LineComponent>(e);
                    case Scripting::ComponentType::TrailComponent:
                        return Add<TrailComponent>(e);
                    case Scripting::ComponentType::TilemapComponent:
                        return Add<TilemapComponent>(e);
                    case Scripting::ComponentType::SpriteAnimatorComponent:
                        return Add<SpriteAnimatorComponent>(e);
                    case Scripting::ComponentType::SortingGroupComponent:
                        return Add<SortingGroupComponent>(e);
                    case Scripting::ComponentType::Light2DComponent:
                        return Add<Light2DComponent>(e);
                    case Scripting::ComponentType::ShadowCaster2DComponent:
                        return Add<ShadowCaster2DComponent>(e);
                    case Scripting::ComponentType::SpriteMaskComponent:
                        return Add<SpriteMaskComponent>(e);
                    case Scripting::ComponentType::SpriteRendererComponent:
                        return Add<SpriteRendererComponent>(e);
                    case Scripting::ComponentType::UIScreenComponent:
                        return Add<UIScreenComponent>(e);
                    case Scripting::ComponentType::UIWorldComponent:
                        return Add<UIWorldComponent>(e);
                    default:
                        return 0;
                }
            }
            catch (...)
            {
                return -1;
            }
        }
        int32_t KANS_SCRIPT_CALL DestroyEntity(uint64_t id) noexcept
        {
            try
            {
                auto e = Resolve(id);
                if (!e)
                    return 0;
                SceneContext()->QueueDestroy(id);
                return 1;
            }
            catch (...)
            {
                return -1;
            }
        }
        template<class T, class F>
        int Component(Entity e, bool write, F operation)
        {
            if (!e.HasComponent<T>())
                return 0;
            auto copy   = e.GetComponent<T>();
            int  result = operation(copy);
            if (write && result > 0)
            {
                if constexpr (std::is_same_v<T, UIScreenComponent> || std::is_same_v<T, UIWorldComponent>)
                    if (copy.Visible != e.GetComponent<T>().Visible)
                        if (auto ui =
                                SceneContext()->GetRenderWorld().GetUIInstance(e, std::is_same_v<T, UIWorldComponent>))
                        {
                            ui->SetSurfaceVisible(copy.Visible);
                            auto& input = SceneContext()->UI();
                            if (!copy.Visible && input.Focus().Instance.lock() == ui)
                                input.SetFocus({});
                        }
                e.SetComponent<T>(copy);
            }
            return result;
        }
        int32_t KANS_SCRIPT_CALL ComponentProperty(uint64_t    id,
                                                   uint32_t    type,
                                                   const char* property,
                                                   int32_t     write,
                                                   Value*      v,
                                                   char*       text,
                                                   int32_t     capacity) noexcept
        {
            try
            {
                if (!id && !type && property && std::string_view(property) == "UI.Locale")
                    return write ? (text && SetUILocale(text) ? 1 : -1) : Copy(UILocale(), text, capacity);
                auto e = Resolve(id);
                if (!e || !v || !property)
                    return 0;
                if (write && !Finite(*v))
                    return -1;
                std::string p(property);
                auto        number = [&](float& x) {
                    if (write)
                        x = v->X;
                    else
                        v->X = x;
                    return 1;
                };
                auto integer = [&](auto& x) {
                    if (write)
                        x = static_cast<std::decay_t<decltype(x)>>(v->Integer);
                    else
                        v->Integer = int64_t(x);
                    return 1;
                };
                auto color = [&](glm::vec4& x) {
                    if (write)
                        x = Vec4(*v);
                    else
                        Store(*v, x);
                    return 1;
                };
                auto asset = [&](AssetID& x) {
                    if (write)
                    {
                        x = Asset(text);
                        return 1;
                    }
                    return Copy(x.ToString(), text, capacity);
                };
                if (type == uint32_t(Scripting::ComponentType::TextComponent))
                    return Component<TextComponent>(e, write, [&](auto& c) {
                        if (p == "Language")
                        {
                            if (!write) return Copy(c.Language, text, capacity);
                            c.Language = text ? text : "";
                            return 1;
                        }
                        if (p == "Text")
                        {
                            if (write)
                            {
                                c.Text = text ? text : "";
                                return 1;
                            }
                            return Copy(c.Text, text, capacity);
                        }
                        if (p == "Color")
                            return color(c.Color);
                        if (p == "FontSize")
                            return write && v->X <= 0 ? -1 : number(c.Size);
                        if (p == "WrapWidth")
                            return write && v->X < 0 ? -1 : number(c.WrapWidth);
                        if (p == "HorizontalAlignment")
                            return write && (v->Integer < 0 || v->Integer > 2) ? -1 : integer(c.Alignment.Horizontal);
                        if (p == "VerticalAlignment")
                            return write && (v->Integer < 0 || v->Integer > 3) ? -1 : integer(c.Alignment.Vertical);
                        if (p == "Billboard")
                            return write && (v->Integer < 0 || v->Integer > 2) ? -1 : integer(c.Billboard);
                        if (p == "OutlineWidth")
                            return write && v->X < 0 ? -1 : number(c.Outline.Width);
                        if (p == "OutlineColor")
                            return color(c.Outline.Color);
                        if (p == "ShadowColor")
                            return color(c.Shadow.Color);
                        if (p == "ShadowSoftness")
                            return write && v->X < 0 ? -1 : number(c.Shadow.Softness);
                        if (p == "ShadowOffset")
                        {
                            if (write)
                                c.Shadow.Offset = Vec2(*v);
                            else
                                Store(*v, c.Shadow.Offset);
                            return 1;
                        }
                        return -1;
                    });
                if (type == uint32_t(Scripting::ComponentType::SpriteRendererComponent) && p == "SortingOrder")
                {
                    if (!e.HasComponent<SpriteRendererComponent>())
                        return 0;
                    int order = ReadSortingOrder(e);
                    integer(order);
                    if (write)
                        WriteSortingOrder(e, order);
                    return 1;
                }
                if (type == uint32_t(Scripting::ComponentType::SpriteRendererComponent))
                    return Component<SpriteRendererComponent>(e, write, [&](auto& c) {
                        if (p == "Texture")
                            return asset(c.Texture);
                        if (p == "Color")
                            return color(c.Color);
                        if (p == "UVRect")
                            return color(c.UVRect);
                        if (p == "FlipX")
                            return integer(c.FlipX);
                        if (p == "FlipY")
                            return integer(c.FlipY);
                        return -1;
                    });
                auto surface = [&](auto& c) {
                    if (p == "Asset")
                        return asset(c.UI);
                    if (p == "Visible")
                        return integer(c.Visible);
                    if (p == "SortOrder")
                        return integer(c.SortOrder);
                    return -1;
                };
                if (type == uint32_t(Scripting::ComponentType::UIScreenComponent))
                    return Component<UIScreenComponent>(e, write, [&](UIScreenComponent& c) {
                        if (p == "Mode")
                            return write && (v->Integer < 0 || v->Integer > 2) ? -1 : integer(c.Mode);
                        if (p == "CloseOnBack")
                            return integer(c.CloseOnBack);
                        if (p == "UseSafeArea")
                            return integer(c.UseSafeArea);
                        if (p == "InitialFocus")
                        {
                            if (!write)
                                return Copy(c.InitialFocus, text, capacity);
                            c.InitialFocus = text ? text : "";
                            return 1;
                        }
                        return surface(c);
                    });
                if (type == uint32_t(Scripting::ComponentType::UIWorldComponent))
                    return Component<UIWorldComponent>(e, write, [&](auto& c) {
                        if (p == "Billboard")
                            return write && (v->Integer < 0 || v->Integer > 2) ? -1 : integer(c.Billboard);
                        if (p == "AlwaysOnTop")
                            return integer(c.AlwaysOnTop);
                        return surface(c);
                    });
                return -1;
            }
            catch (...)
            {
                return -1;
            }
        }
        std::shared_ptr<UIInstance> Instance(const WidgetAddress* address)
        {
            if (!address)
                return {};
            auto e = Resolve(address->Entity);
            auto ui = e ? SceneContext()->GetRenderWorld().GetUIInstance(e, !address->Screen) : nullptr;
            if (ui && address->Path && address->Key && *address->Key)
            {
                auto widget = ui->Find(address->Path);
                if (widget && widget->Key != address->Key &&
                    (widget->Key.find("runtime:") == 0 || std::string_view(address->Key).find("runtime:") == 0))
                    return {};
            }
            return ui;
        }
        struct AnimationWait
        {
            std::shared_ptr<bool> Completed;
            size_t                Observers = 1;
        };
        std::map<uint64_t, AnimationWait> AnimationWaits;
        uint64_t                          NextWait = 0;

        int32_t KANS_SCRIPT_CALL UIAnimationCommand(int32_t              op,
                                                    const WidgetAddress* address,
                                                    const char*          text,
                                                    uint64_t*            token) noexcept
        {
            try
            {
                if (!token)
                    return 0;
                if (op == 6 || op == 7)
                {
                    auto found = AnimationWaits.find(*token);
                    if (found == AnimationWaits.end())
                        return -1;
                    if (op == 7)
                    {
                        if (!--found->second.Observers)
                            AnimationWaits.erase(found);
                        return 1;
                    }
                    // All waits share one reference. The playback owns the other until stopped or displaced.
                    const auto& completed = found->second.Completed;
                    return *completed ? 1 : completed.use_count() == 1 ? -1 : 0;
                }
                auto ui = Instance(address);
                if (!ui || (!ui->Data() && op != 4) || !address->Path || !text ||
                    !SceneContext()->IsEntityActive(Resolve(address->Entity)))
                    return 0;
                const std::string path(address->Path);
                std::string       name(text);
                if (op == 1)
                    return ui->StopAnimation(name, path);
                if (op == 2)
                    return ui->IsAnimationPlaying(name, path);
                if (ui->Data() && (op == 4 || op == 5))
                {
                    name = op == 4 ? ui->Data()->OnOpen : ui->Data()->OnClose;
                    if (name.empty() || !ui->IsAnimationPlaying(name))
                        return 1;
                }
                else if (ui->Data())
                {
                    if (!ui->PlayAnimation(name, path))
                    {
                        CORE_WARN("Cannot play UI animation '{}' on entity {}", name, address->Entity);
                        return 0;
                    }
                    if (op == 0)
                        return 1;
                }
                auto ticket = ui->Data() ? ui->WatchAnimation(name, path) : ui->WatchOpen();
                if (!ticket)
                    return 0;
                for (auto& [id, wait] : AnimationWaits)
                    if (wait.Completed == ticket)
                    {
                        *token = id;
                        ++wait.Observers;
                        return 1;
                    }
                *token = ++NextWait;
                AnimationWaits.emplace(*token, AnimationWait {std::move(ticket)});
                return 1;
            }
            catch (const std::exception& error)
            {
                CORE_WARN("UI animation failed: {}", error.what());
                return 0;
            }
        }
        UITarget Target(const WidgetAddress& a, const std::shared_ptr<UIInstance>& i, const UIRuntimeWidget& w)
        {
            return {i, w.Path, w.Key, UUID(a.Entity), a.Screen != 0};
        }
        int MaterialParameterProperty(UIInstance&            instance,
                                      const UIRuntimeWidget& widget,
                                      const std::string&     p,
                                      Value*                 v,
                                      char*                  text,
                                      int                    capacity)
        {
            const bool set     = p.rfind("MaterialSet.", 0) == 0;
            const bool clear   = p.rfind("MaterialClear.", 0) == 0;
            const auto name    = p.substr(set || clear ? 14 : 12);
            const auto width   = set ? uint32_t(p[12] - '0') : 1u;
            const auto invalid = [&](const std::string& reason) {
                return -Copy("Material parameter '" + name + "': " + reason, text, capacity);
            };
            v->Integer = 0;
            if (!widget.Material().IsValid())
                return set || clear ? invalid("widget has no material") : 1;
            if (set && !Finite(*v))
                return invalid("expected finite values");
            if (name.empty() || name.size() > 255 ||
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                    std::string::npos ||
                std::isdigit(static_cast<unsigned char>(name.front())) || width < 1 || width > 4)
                return invalid("invalid name or width");
            const std::array<float, 4> lanes {v->X, v->Y, v->Z, v->W};
            const auto                 readOverride = [&](uint32_t expected) {
                if (!widget.Parameters)
                    return false;
                for (const auto& entry : *widget.Parameters)
                {
                    if (entry.Parameter != name || (expected && entry.Width != expected))
                        continue;
                    if (!expected)
                    {
                        const auto pending = widget.PendingParameters.find({name, entry.Width});
                        if (pending == widget.PendingParameters.end() || pending->second != widget.Material())
                            continue;
                    }
                    Store(*v, glm::vec4(entry.Value[0], entry.Value[1], entry.Value[2], entry.Value[3]));
                    v->Integer = 1;
                    return true;
                }
                return false;
            };
            auto* assets = SceneContext()->GetAssetManager();
            auto  loaded =
                assets ? assets->Request<MaterialDataAsset>(widget.Material()) : AssetLoadStatus<MaterialDataAsset> {};
            AssetLoadStatus<ShaderDataAsset> program;
            if (loaded.IsReady())
            {
                const auto id = loaded.Asset->GetData().Shader;
                if (!id.IsValid())
                    return invalid("expected a UI material");
                program = assets->Request<ShaderDataAsset>(id);
            }
            if (!program.IsReady())
            {
                if (loaded.State == AssetLoadState::Failed || program.State == AssetLoadState::Failed)
                    return 1; // The renderer reports the failed asset once and draws the picture.
                if (set)
                    return instance.SetMaterialParameter(widget.Path, name, width, &lanes, true) ? 1 : -1;
                if (clear)
                {
                    for (uint32_t count = 1; count <= 4; ++count)
                        if (!instance.SetMaterialParameter(widget.Path, name, count, nullptr))
                            return -1;
                    return 1;
                }
                readOverride(0);
                return 1;
            }
            const auto& material = loaded.Asset->GetData();
            const auto& shader   = program.Asset->GetData();
            if (shader.Domain != ShaderDomain::UI || !material.Bindings)
                return invalid("expected a UI material");
            widget.ValidatePendingParameters(shader);
            for (const auto& stage : shader.Reflection)
                for (const auto& binding : stage.Bindings)
                    if (binding.Set == 1)
                        for (const auto& member : binding.Members)
                        {
                            if (member.Name != name)
                                continue;
                            const auto expected = member.Components;
                            if (set && width != expected)
                            {
                                static const char* types[] = {"", "float", "Vector2", "Vector3", "Vector4"};
                                return invalid(std::string("expected ") + types[expected]);
                            }
                            if (set || clear)
                                return instance.SetMaterialParameter(
                                           widget.Path, name, expected, clear ? nullptr : &lanes) ?
                                           1 :
                                           -1;
                            if (readOverride(expected))
                                return 1;
                            auto packed = PackMaterialUniforms(
                                material, shader.Reflection, *material.Bindings, 64 * 1024 * 1024, shader.Domain);
                            if (auto blocks = std::get_if<std::vector<MaterialUniformBlock>>(&packed))
                                for (const auto& block : *blocks)
                                    if (block.Binding == binding.Binding)
                                    {
                                        glm::vec4 value(0);
                                        std::memcpy(
                                            &value, block.Bytes.data() + member.Offset, expected * sizeof(float));
                                        Store(*v, value);
                                        v->Integer = 1;
                                        return 1;
                                    }
                            return -1;
                        }
            std::string names;
            for (const auto& stage : shader.Reflection)
                for (const auto& binding : stage.Bindings)
                    if (binding.Set == 1)
                        for (const auto& member : binding.Members)
                            names += (names.empty() ? "" : ", ") + member.Name;
            return invalid("unknown name. Available parameters: " + (names.empty() ? "none" : names));
        }

        int32_t KANS_SCRIPT_CALL WidgetProperty(const WidgetAddress* a,
                                                const char*          property,
                                                int32_t              write,
                                                Value*               v,
                                                char*                text,
                                                int32_t              capacity) noexcept
        {
            try
            {
                auto i = Instance(a);
                if (!i || !i->Data() || !a->Path || !v || !property)
                    return 0;
                const std::string path(a->Path), p(property);
                // A path remains usable through transactional asset refresh, even if the source ID changes.
                auto w = i->Find(path);
                if (!w)
                    return 0;
                if (write && !Finite(*v) && p.rfind("MaterialSet.", 0) != 0)
                    return -1;
                if (p == "EventValid")
                {
                    v->Integer = w->Key == (a->Key ? a->Key : "");
                    return 1;
                }
                if (p == "Key")
                    return Copy(w ? w->Key : "", text, capacity);
                if (p == "Type")
                {
                    v->Integer = path.empty() ? -1 : int(w->Data.Type);
                    return 1;
                }
                if (p == "Name")
                    return Copy(w ? w->Data.Name : "", text, capacity);
                if (p == "ChildCount")
                {
                    v->Integer = path.empty() ? i->Widgets().size() : w->Children.size();
                    return 1;
                }
                if (p == "ChildPath")
                {
                    auto& children = path.empty() ? i->Widgets() : w->Children;
                    return v->Integer >= 0 && size_t(v->Integer) < children.size() ?
                               Copy(children[size_t(v->Integer)].Path, text, capacity) :
                               -1;
                }
                if (!w)
                    return -1; // The virtual canvas root exposes lookup and children only.
                auto t = Target(*a, i, *w);
                if (write && p == "PlaySprite")
                    return i->PlaySprite(path, text ? text : "") ? 1 : -1;
                if (write && p == "Remove")
                {
                    if (!i->Remove(path))
                        return -1;
                    SceneContext()->UI().Forget(t);
                    return 1;
                }
                if (write && p.find("AddChild.") == 0 && text)
                {
                    if (v->Integer < 0 || v->Integer > int(UIWidgetType::Tabs))
                        return -1;
                    static uint64_t nextID = uint64_t(-1);
                    UIWidget        child;
                    child.ID   = nextID--;
                    child.Type = UIWidgetType(v->Integer);
                    child.Name = text;
                    if (child.Type == UIWidgetType::UIInstance)
                        child.Properties["UI"] = p.substr(9);
                    return i->AddChild(path, std::move(child)) ? 1 : -1;
                }
                if (p == "IsOpen")
                {
                    v->Integer = SceneContext()->UI().IsOpen(t);
                    return 1;
                }
                if (write && p == "Open")
                    return SceneContext()->UI().OpenDropdown(t) ? 1 : -1;
                if (write && p == "Close")
                {
                    SceneContext()->UI().CloseDropdown(t);
                    return 1;
                }
                if (write && p == "ScrollTo")
                    return i->ScrollTo(path, int(v->Integer)) ? 1 : -1;
                if (write && p == "Items" && text)
                {
                    if (w->Data.Type != UIWidgetType::Dropdown && !w->List)
                        return -1;
                    // BinaryWriter uses little-endian int32 lengths. Never keep the caller's buffer.
                    auto length = [&]() {
                        if (capacity < 4)
                            throw std::invalid_argument("Incomplete UI items");
                        uint32_t result = 0;
                        for (int shift = 0; shift < 32; shift += 8)
                            result |= uint32_t(uint8_t(*text++)) << shift;
                        capacity -= 4;
                        return result;
                    };
                    auto field = [&]() {
                        auto bytes = length();
                        if (bytes > uint32_t(capacity))
                            throw std::invalid_argument("Incomplete UI item text");
                        std::string result(text, bytes);
                        text += bytes;
                        capacity -= int(bytes);
                        return result;
                    };
                    auto count = length();
                    if (count > uint32_t(capacity / 8))
                        return -1;
                    YAML::Node items(YAML::NodeType::Sequence);
                    for (uint32_t j = 0; j < count; ++j)
                    {
                        auto label = field();
                        auto key   = field();
                        if (key.empty())
                            items.push_back(label);
                        else
                        {
                            if (!ValidStringKey(key))
                                return -1;
                            YAML::Node item;
                            item["Text"]    = label;
                            item["TextKey"] = key;
                            items.push_back(item);
                        }
                    }
                    bool ok = !capacity && SceneContext()->UI().SetValue(t, items);
                    Remember();
                    return ok ? 1 : -1;
                }
                if (p == "Focus")
                {
                    if (path.empty())
                        return -1;
                    bool ok = SceneContext()->UI().SetFocus(t);
                    Remember();
                    return ok ? 1 : -1;
                }
                if (p == "IsFocused")
                {
                    const auto& f = SceneContext()->UI().Focus();
                    v->Integer = f.Entity == t.Entity && f.Screen == t.Screen && f.Path == t.Path && f.Key == t.Key &&
                                 f.Instance.lock() == i;
                    return 1;
                }
                if (p == "Position" || p == "Size" || p == "Rect")
                {
                    auto canvas =
                        a->Screen ?
                            PictureCanvas(SceneContext()->GetUIViewport(), SceneContext()->GetPicture()).Pixels() :
                            i->Data()->ReferenceResolution;
                    if (canvas.x <= 1 || canvas.y <= 1)
                        canvas = i->Data()->ReferenceResolution;
                    i->Update(canvas);
                    if (!write)
                    {
                        if (p == "Rect")
                            Store(*v, w->Bounds);
                        else
                            Store(*v,
                                  p == "Position" ? glm::vec2(w->Bounds) :
                                                    glm::vec2(w->Bounds.z - w->Bounds.x, w->Bounds.w - w->Bounds.y));
                        return 1;
                    }
                    if (p == "Rect")
                        return -1;
                    auto rect = w->Data.Rect;
                    if (path.empty())
                        (p == "Position" ? rect.Position : rect.Size) = Vec2(*v);
                    else
                    {
                        // Translate canvas-pixel edits back to anchored local rect coordinates.
                        auto        basis = glm::mat2(w->Transform);
                        const float scale = i->PixelScale();
                        if (scale <= 0)
                            return -1;
                        if (p == "Position")
                        {
                            float     angle = glm::radians(rect.Rotation), c = std::cos(angle), sn = std::sin(angle);
                            glm::mat2 local(c * rect.Scale.x, sn * rect.Scale.x, -sn * rect.Scale.y, c * rect.Scale.y);
                            if (std::abs(glm::determinant(local)) < 1e-8f)
                                return -1;
                            auto parent = basis * glm::inverse(local);
                            if (std::abs(glm::determinant(parent)) < 1e-8f)
                                return -1;
                            auto delta = glm::inverse(parent) * (Vec2(*v) - glm::vec2(w->Bounds)) / scale;
                            for (int axis = 0; axis < 2; ++axis)
                                if (rect.AnchorsMin[axis] == rect.AnchorsMax[axis])
                                    rect.Position[axis] += delta[axis];
                                else
                                {
                                    rect.Offsets[axis] += delta[axis];
                                    rect.Offsets[axis + 2] -= delta[axis];
                                }
                        }
                        else
                        {
                            for (int col = 0; col < 2; ++col)
                                for (int row = 0; row < 2; ++row)
                                    basis[col][row] = std::abs(basis[col][row]);
                            if (std::abs(glm::determinant(basis)) < 1e-8f)
                                return -1;
                            auto size = glm::inverse(basis) * Vec2(*v);
                            if (size.x < 0 || size.y < 0)
                                return -1;
                            for (int axis = 0; axis < 2; ++axis)
                                if (rect.AnchorsMin[axis] == rect.AnchorsMax[axis])
                                    rect.Size[axis] = size[axis] / scale;
                                else
                                    rect.Offsets[axis + 2] += (w->Size[axis] - size[axis]) / scale;
                        }
                    }
                    return i->SetRect(path, rect) ? 1 : -1;
                }
                if (p == "Placeholder")
                {
                    if (w->Data.Type != UIWidgetType::InputField)
                        return -1;
                    auto name  = UIProperty<std::string>(w->Data, "Placeholder", "");
                    auto child = name.empty() ? nullptr : i->Find(path + '/' + name);
                    if (!child && !name.empty())
                        child = i->Find(name);
                    if (!write)
                        return Copy(child ? UIProperty<std::string>(child->Data, "Text", "") : "", text, capacity);
                    if (!child)
                    {
                        UIWidget placeholder;
                        placeholder.ID                 = w->Data.ID ^ (uint64_t(1) << 63);
                        placeholder.Name               = "__ScriptPlaceholder";
                        placeholder.Type               = UIWidgetType::Text;
                        placeholder.Rect.Pivot         = {0, 0};
                        placeholder.Rect.AnchorsMax    = {1, 1};
                        placeholder.Rect.Size          = {0, 0};
                        if (!w->Styled)
                            placeholder.Properties["Size"] = UIProperty<float>(w->Data, "Size", 16);
                        placeholder.Properties["Text"] = text ? text : "";
                        if (!i->AddChild(path, std::move(placeholder)) ||
                            !i->SetProperty(path, "Placeholder", YAML::Node("__ScriptPlaceholder")))
                            return -1;
                        return 1;
                    }
                    return i->SetText(child->Path, text ? text : "") ? 1 : -1;
                }
                if (p == "Material" || p == "ClearMaterialOverride" || p.rfind("MaterialSet.", 0) == 0 ||
                    p.rfind("MaterialGet.", 0) == 0 || p.rfind("MaterialClear.", 0) == 0)
                {
                    if (path.empty() || w->Data.Type == UIWidgetType::Text || w->Data.Type == UIWidgetType::UIInstance)
                        return -1;
                    if (p == "ClearMaterialOverride")
                        return i->SetMaterialOverride(path, std::nullopt) ? 1 : -1;
                    if (p == "Material")
                    {
                        if (!write)
                            return Copy(w->Material().IsValid() ? w->Material().ToString() : "", text, capacity);
                        return i->SetMaterialOverride(path, Asset(text)) ? 1 : -1;
                    }
                    return MaterialParameterProperty(*i, *w, p, v, text, capacity);
                }
                if (p == "ResolvedText" && !write)
                {
                    i->SetTableAssets(SceneContext()->GetAssetManager());
                    return Copy(
                        w->Label ? w->Label->Text : UIProperty<std::string>(w->Data, "Text", ""), text, capacity);
                }
                if (write && p.rfind("Icon.", 0) == 0 && text && ValidStringKey(p.substr(5)))
                {
                    const YAML::Node props = w->Data.Properties;
                    auto icons = props["Icons"] ? YAML::Clone(props["Icons"]) : YAML::Node(YAML::NodeType::Map);
                    if (*text)
                        icons[p.substr(5)] = text;
                    else
                        icons.remove(p.substr(5));
                    return i->SetProperty(path, "Icons", icons) ? 1 : -1;
                }
                const std::string nativeName = p == "FontSize" ? "Size" : p;
                const bool str = p == "ItemStyle" || p == "TooltipStyle" || p == "ItemTemplate" || p == "Tooltip" ||
                                 p == "TooltipKey" || p == "Direction" || p == "TextKey" || p == "StringTable" ||
                                 p == "Text" || p == "Texture" || p == "GamepadTexture" || p == "CursorTexture" ||
                                 p == "Style" || p == "CornerMode" || p == "NavUp" || p == "NavDown" ||
                                 p == "NavLeft" || p == "NavRight";
                const bool flag =
                    p == "RichText" || p == "Visible" || p == "Enabled" || p == "Interactable" || p == "IsOn";
                const bool integer =
                    p == "ItemCount" || p == "SelectedIndex" || p == "CharacterLimit" || p == "BlurRadius";
                const bool vector4 =
                    p == "FillColor" || p == "Color" || p == "UVRect" || p == "CornerRadius" || p == "BorderColor";
                const bool        vector2    = p == "ScrollPosition" || p == "CursorHotspot";
                const bool scalar = p == "RowHeight" || p == "BorderWidth" || p == "Opacity" || p == "FontSize" ||
                                    p == "Value" || p == "Min" || p == "Max";
                if (!str && !flag && !integer && !vector4 && !vector2 && !scalar)
                    return -1;
                if (write)
                {
                    YAML::Node n;
                    if (str)
                        n = text ? text : "";
                    else if (flag)
                        n = v->Integer != 0;
                    else if (integer)
                        n = v->Integer;
                    else if (vector4)
                        n = UIEncode(Vec4(*v));
                    else if (vector2)
                        n = UIEncode(Vec2(*v));
                    else
                        n = v->X;
                    bool isValue = p == "SelectedIndex" || p == "IsOn" || p == "Value" ||
                                   (p == "ScrollPosition" && !w->List) || p == "Text";
                    const bool affectsValue =
                        (w->Data.Type == UIWidgetType::ProgressBar && (p == "Min" || p == "Max")) ||
                        (w->List && p == "ItemCount");
                    bool ok = affectsValue ? SceneContext()->UI().SetValue(t, n, nativeName) :
                              isValue      ? SceneContext()->UI().SetValue(t, n) :
                                             i->SetProperty(path, nativeName, n);
                    Remember();
                    return ok ? 1 : -1;
                }
                if (p == "Visible")
                    v->Integer = w->Data.Visible;
                else if (p == "Enabled")
                    v->Integer = w->Data.Enabled;
                else if (flag)
                    v->Integer =
                        UIProperty<bool>(w->Data, nativeName, p == "Interactable" && UIInteractive(w->Data.Type));
                else if (p == "ScrollPosition" && w->List)
                    Store(*v, w->ListPosition());
                else if (p == "ItemCount")
                    v->Integer = w->ItemCount();
                else if (p == "SelectedIndex")
                    v->Integer = i->Value(path).as<int>();
                else if (integer)
                    v->Integer = UIProperty<int>(w->Data, nativeName, p == "BlurRadius" ? 8 : 0);
                else if (str)
                    return Copy(UIProperty<std::string>(w->Data,
                                                        nativeName,
                                                        p == "CornerMode" ? "Fixed" :
                                                        p == "Direction"  ? "LeftToRight" :
                                                                            ""),
                                text,
                                capacity);
                else if (p == "FillColor")
                    Store(*v,
                          UIVec4(w->Data.Properties["FillColor"],
                                 UIVec4(w->Data.Properties["Color"], glm::vec4(.23f, .51f, .96f, 1))));
                else if (vector4)
                    Store(*v,
                          UIVec4(w->Data.Properties[nativeName], p == "UVRect" ? glm::vec4(0, 0, 1, 1) :
                                 p == "CornerRadius" ? glm::vec4(0) : glm::vec4(1)));
                else if (vector2)
                    Store(*v, UIVec2(w->Data.Properties[nativeName]));
                else
                    v->X = UIProperty<float>(w->Data,
                                             nativeName,
                                             p == "Opacity" || p == "Max" ? 1 :
                                             p == "FontSize"              ? 16 :
                                             p == "RowHeight"             ? 32 :
                                                                            0);
                return 1;
            }
            catch (...)
            {
                return -1;
            }
        }
        int32_t KANS_SCRIPT_CALL
        ReadUIEvent(int32_t index, Scripting::UIEventData* out, int32_t field, char* text, int32_t capacity) noexcept
        {
            try
            {
                if (!out || !SceneContext())
                    return 0;
                Event        focused;
                const Event* event = nullptr;
                if (index == -1)
                {
                    const auto& f = SceneContext()->UI().Focus();
                    if (!f)
                        return 0;
                    WidgetAddress address {uint64_t(f.Entity), f.Screen ? 1 : 0, 0, f.Path.c_str(), f.Key.c_str()};
                    auto          instance = Instance(&address);
                    auto          widget   = instance ? instance->Find(f.Path) : nullptr;
                    if (!widget || widget->Key != f.Key || instance != f.Instance.lock())
                        return 0;
                    focused = Pack(f);
                    event   = &focused;
                }
                else if (index >= 0 && size_t(index) < Frame.size())
                    event = &Frame[size_t(index)];
                if (!event)
                    return 0;
                *out = event->Data;
                return Copy(field == 0 ? event->Path :
                            field == 1 ? event->Key :
                            field == 3 ? event->RowKey :
                                         event->Text,
                            text,
                            capacity);
            }
            catch (...)
            {
                return -1;
            }
        }
        int32_t KANS_SCRIPT_CALL UIUtility(int32_t operation, const WidgetAddress* a, Value* v) noexcept
        {
            try
            {
                auto s = SceneContext();
                if (!s || !v)
                    return 0;
                if (operation == 11)
                {
                    const auto  viewport = PictureCanvas(s->GetUIViewport(), s->GetPicture());
                    auto        bounds   = UISafeBounds(viewport.Pixels(), viewport.SafeInsets);
                    Store(*v, glm::vec4(bounds.x, bounds.y, bounds.z - bounds.x, bounds.w - bounds.y));
                    return 1;
                }
                if (operation == 6)
                {
                    v->Integer = int(s->UI().Device());
                    return 1;
                }
                if (operation == 7)
                {
                    v->Integer = int64_t(s->UI().TopScreen());
                    return 1;
                }
                if (operation == 8)
                    return a && s->PushScreen(UUID(a->Entity));
                if (operation == 9)
                    return s->PopScreen();
                if (operation == 10)
                {
                    s->FlushScreens();
                    if (s->UI().BlockGame)
                        ScriptInput::Route(s->UI());
                    return 1;
                }
                if (operation == 4)
                {
                    s->UI().SetFocus({});
                    Remember();
                    return 1;
                }
                if (operation == 5)
                    return s->UI().IsPointerOverUI();
                if (operation == 2)
                {
                    auto view = MakeRuntimeView(*s, glm::uvec2(s->GetUIViewport().Pixels()));
                    if (!view)
                        return 0;
                    const auto& viewport = s->GetUIViewport();
                    const auto  layout   = LayoutPicture(view->Picture, glm::uvec2(viewport.Pixels()));
                    const auto  main     = s->GetCameraEntity();
                    CameraPass  pass {
                        main.GetUUID(), {}, main.GetComponent<CameraComponent>(), s->GetWorldTransform(main)};
                    const auto rect = pass.Pixels(layout.Size);
                    if (!rect.z || !rect.w)
                        return 0;
                    auto c = pass.CameraFor({rect.z, rect.w});
                    PresentedCamera(c, view->Picture, CameraLayout(layout, rect));
                    auto        eye = c.viewMatrix * glm::vec4(v->X, v->Y, v->Z, 1);
                    if (eye.z >= 0)
                        return 0;
                    auto clip = c.camera.GetProjectionMatrix() * eye;
                    if (clip.w <= 0)
                        return 0;
                    auto p = glm::vec2(clip) / clip.w;
                    p      = glm::vec2(rect) + glm::vec2((p.x + 1) * .5f, (1 - p.y) * .5f) * glm::vec2(rect.z, rect.w);
                    p      = layout.ToWindow(p) / viewport.Scale + viewport.Origin;
                    Store(*v, p);
                    return 1;
                }
                auto i = Instance(a);
                if (!i || !i->Data() || !a->Screen)
                    return 0;
                const auto viewport = PictureCanvas(s->GetUIViewport(), s->GetPicture());
                if (operation == 0)
                    Store(*v, viewport.Map(Vec2(*v)));
                else if (operation == 1)
                {
                    if (viewport.Scale.x <= 0 || viewport.Scale.y <= 0)
                        return 0;
                    Store(*v, Vec2(*v) / viewport.Scale + viewport.Origin);
                }
                else
                    return 0;
                return 1;
            }
            catch (...)
            {
                return -1;
            }
        }
    } // namespace
    void Install(Scripting::NativeApi& api)
    {
        api.AddComponent      = &AddComponent;
        api.DestroyEntity     = &DestroyEntity;
        api.ComponentProperty = &ComponentProperty;
        api.WidgetProperty    = &WidgetProperty;
        api.ReadUIEvent       = &ReadUIEvent;
        api.UIUtility         = &UIUtility;
        api.UIAnimationCommand = &UIAnimationCommand;
    }
    void BeginFrame()
    {
        Remember();
        Frame.clear();
        Frame.swap(Pending);
    }
    void Reset()
    {
        AnimationWaits.clear();
        Seen = 0;
        Pending.clear();
        Frame.clear();
    }
} // namespace Kans::ScriptUI
