#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <vector>
#include "Kans3D/Physics/Scene/PhysicsComponents.h"
#include "Kans3D/Physics/PhysicsSettings.h"
#include "PhysicsSettings2D.h"
namespace Kans
{
    enum class BodyType2D
    {
        Static,
        Kinematic,
        Dynamic
    };
    enum class JointType2D
    {
        Distance,
        Hinge,
        Slider,
        Wheel,
        Weld,
        Target
    };
    struct RigidBody2DComponent
    {
        BodyType2D           Type          = BodyType2D::Dynamic;
        PhysicsInterpolation Interpolation = PhysicsInterpolation::Interpolate;
        float                Mass = 1, LinearDamping = 0, AngularDamping = 0, GravityScale = 1;
        bool LockX = false, LockY = false, LockRotation = false, Bullet = false, Sleep = true, Enabled = true;
        template<class F>
        void Fields(F f)
        {
            f("Enabled", Enabled);
            f("Type", Type);
            f("Mass", Mass);
            f("Linear damping", LinearDamping);
            f("Angular damping", AngularDamping);
            f("Gravity scale", GravityScale);
            f("Lock X", LockX);
            f("Lock Y", LockY);
            f("Lock rotation", LockRotation);
            f("Bullet", Bullet);
            f("Allow sleep", Sleep);
            f("Interpolation", Interpolation);
        }
    };
    struct PhysicsMaterial2D
    {
        float              Friction = .6f, Bounce = 0;
        PhysicsCombineMode FrictionCombine = PhysicsCombineMode::Average, BounceCombine = PhysicsCombineMode::Average;
    };
    struct Collider2D
    {
        glm::vec2         Offset {};
        int               Layer   = 0;
        bool              Trigger = false, Enabled = true, OneWay = false;
        glm::vec2         Direction {0, 1};
        float             Angle = 60, Margin = .05f, BeltSpeed = 0;
        PhysicsMaterial2D Material;
        template<class F>
        void Common(F f)
        {
            f("Enabled", Enabled);
            f("Offset", Offset);
            f("Layer", Layer);
            f("Trigger", Trigger);
            f("Friction", Material.Friction);
            f("Friction combine", Material.FrictionCombine);
            f("Bounce", Material.Bounce);
            f("Bounce combine", Material.BounceCombine);
            f("One way", OneWay);
            f("Direction", Direction);
            f("Half angle", Angle);
            f("Margin", Margin);
            f("Belt speed", BeltSpeed);
        }
    };
    struct BoxCollider2DComponent : Collider2D
    {
        glm::vec2 Size {1};
        bool      PerFrame = false, PictureAxes = false;
        template<class F>
        void Fields(F f)
        {
            f("Size", Size);
            f("Fit each frame", PerFrame);
            Common(f);
            f("Use sprite axes", PictureAxes);
        }
    };
    struct CircleCollider2DComponent : Collider2D
    {
        float Radius = .5f;
        template<class F>
        void Fields(F f)
        {
            f("Radius", Radius);
            Common(f);
        }
    };
    struct CapsuleCollider2DComponent : Collider2D
    {
        float Radius = .5f, Height = 2;
        template<class F>
        void Fields(F f)
        {
            f("Radius", Radius);
            f("Height", Height);
            Common(f);
        }
    };
    struct PolygonCollider2DComponent : Collider2D
    {
        std::vector<glm::vec2> Points {{-.5f, -.5f}, {.5f, -.5f}, {0, .5f}};
        bool                   PerFrame = false, PictureAxes = false;
        float                  Accuracy = 1;
        template<class F>
        void Fields(F f)
        {
            f("Points", Points);
            f("Accuracy in pixels", Accuracy);
            f("Fit each frame", PerFrame);
            Common(f);
            f("Use sprite axes", PictureAxes);
        }
    };
    struct EdgeCollider2DComponent : Collider2D
    {
        std::vector<glm::vec2> Points {{.5f, 0}, {-.5f, 0}};
        bool                   Loop = false;
        template<class F>
        void Fields(F f)
        {
            f("Points", Points);
            f("Loop", Loop);
            Common(f);
        }
    };
    struct Area2DComponent
    {
        glm::vec2 Force {}, Gravity {0, -9.81f};
        float     Damping = 0, Attraction = 0;
        bool      OverrideGravity = false, Enabled = true;
        template<class F>
        void Fields(F f)
        {
            f("Enabled", Enabled);
            f("Force", Force);
            f("Damping", Damping);
            f("Override gravity", OverrideGravity);
            f("Gravity", Gravity);
            f("Attraction", Attraction);
        }
    };
    struct Joint2DComponent
    {
        JointType2D Type      = JointType2D::Distance;
        uint64_t    Connected = 0;
        glm::vec2   Anchor {}, OtherAnchor {}, Axis {1, 0};
        float Length = 1, Hertz = 0, Damping = .7f, Lower = -1, Upper = 1, Speed = 0, MotorForce = 100, BreakForce = 0;
        bool  Limits = false, Motor = false, Collide = false, Enabled = true;
        template<class F>
        void Fields(F f)
        {
            f("Enabled", Enabled);
            f("Type", Type);
            f("Connected body", Connected);
            f("Anchor", Anchor);
            f("Other anchor", OtherAnchor);
            f("Axis", Axis);
            f("Length", Length);
            f("Spring Hz", Hertz);
            f("Damping", Damping);
            f("Limits", Limits);
            f("Lower", Lower);
            f("Upper", Upper);
            f("Motor", Motor);
            f("Speed", Speed);
            f("Motor force", MotorForce);
            f("Break force", BreakForce);
            f("Collide", Collide);
        }
    };
    struct CharacterController2DComponent
    {
        float Radius = .35f, Height = 1.8f, Slope = 45, Step = .25f, Snap = .1f, Push = 0;
        int   Layer   = 0;
        bool  Enabled = true;
        template<class F>
        void Fields(F f)
        {
            f("Enabled", Enabled);
            f("Radius", Radius);
            f("Height", Height);
            f("Slope", Slope);
            f("Step height", Step);
            f("Ground snap", Snap);
            f("Push impulse", Push);
            f("Layer", Layer);
        }
    };
    template<class F>
    void ForColliders2D(F f)
    {
        f(static_cast<BoxCollider2DComponent*>(nullptr));
        f(static_cast<CircleCollider2DComponent*>(nullptr));
        f(static_cast<CapsuleCollider2DComponent*>(nullptr));
        f(static_cast<PolygonCollider2DComponent*>(nullptr));
        f(static_cast<EdgeCollider2DComponent*>(nullptr));
    }
    template<class F>
    void ForPhysics2D(F f)
    {
        f(static_cast<RigidBody2DComponent*>(nullptr));
        ForColliders2D(f);
        f(static_cast<Area2DComponent*>(nullptr));
        f(static_cast<Joint2DComponent*>(nullptr));
        f(static_cast<CharacterController2DComponent*>(nullptr));
    }
    class ComponentRegistry;
    class Entity;
    class AssetManager;
    class AssetID;
    AssetID SpriteForPhysics2D(Entity entity);
    KANS_API void RegisterPhysics2D(ComponentRegistry&);
    KANS_API bool FitSprite2D(Entity entity, AssetManager& assets, BoxCollider2DComponent& shape);
    KANS_API bool FitSprite2D(Entity entity, AssetManager& assets, PolygonCollider2DComponent& shape);
} // namespace Kans
