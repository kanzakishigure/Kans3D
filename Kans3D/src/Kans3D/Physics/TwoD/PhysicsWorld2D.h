#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <glm/glm.hpp>
namespace Kans
{
    class Scene;
    struct Hit2D
    {
        uint64_t  Entity = 0, Body = 0;
        glm::vec2 Point {}, Normal {};
        float     Fraction = 0;
        uint32_t  Kind     = 0;
    };
    struct ContactFilter2D
    {
        uint32_t Layers   = UINT32_MAX;
        bool     Triggers = false;
        uint64_t Ignore   = 0;
    };
    struct ContactPoint2D
    {
        uint64_t  ColliderA, ColliderB;
        glm::vec2 Position, Normal;
        float     Impulse;
        std::optional<glm::ivec2> CellA, CellB;
    };
    struct Contact2D
    {
        uint64_t              A = 0, B = 0;
        glm::vec2             Normal {}, Point {}, SecondPoint {};
        float                 Impulse   = 0;
        int                   Points    = 0;
        bool                  Trigger   = false;
        const ContactPoint2D* Contacts  = nullptr;
        uint64_t              ColliderA = 0, ColliderB = 0;
        std::optional<glm::ivec2> CellA, CellB;
    };
    enum class Event2D
    {
        Enter,
        Stay,
        Exit,
        Break
    };
    struct CharacterState2D
    {
        glm::vec2 Normal {};
        uint64_t  Platform = 0;
        bool      Grounded = false, Wall = false, Ceiling = false;
    };
    class PhysicsWorld2D
    {
    public:
        explicit PhysicsWorld2D(Scene& scene);
        static PhysicsWorld2D* For(Scene&, bool syncTiles = true);
        ~PhysicsWorld2D();
        void             Synchronize();
        void             RetireSceneEntities();
        void             Step(float seconds);
        void             WriteTransforms(float alpha);
        void             Draw();
        void             SetVelocity(uint64_t id, glm::vec2 value);
        glm::vec2        Velocity(uint64_t id) const;
        void             SetAngularVelocity(uint64_t id, float value);
        float            AngularVelocity(uint64_t id) const;
        void             Force(uint64_t id, glm::vec2 value, bool impulse = false);
        void             DropThrough(uint64_t id, float seconds = .25f);
        void             Move(uint64_t id, glm::vec2 displacement);
        CharacterState2D Character(uint64_t id) const;
        int              Cast(glm::vec2       start,
                              glm::vec2       delta,
                              glm::vec2       halfSize,
                              float           radius,
                              Hit2D*          hits,
                              int             capacity,
                              ContactFilter2D filter = {}) const;
        int              Overlap(glm::vec2       center,
                                 glm::vec2       halfSize,
                                 float           radius,
                                 Hit2D*          hits,
                                 int             capacity,
                                 ContactFilter2D filter = {}) const;
        bool             ClosestPoint(uint64_t id, glm::vec2 point, glm::vec2& result) const;
        std::function<void(Event2D, const Contact2D&)> OnEvent;
        float                                          SolverMilliseconds() const;
        size_t                                         Bytes() const;
        size_t                                         ShapeCount() const;
        bool                                           IsAwake(uint64_t id) const;
        uint64_t                                       MassUpdates() const;
        uint64_t                                       StateHash() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };
} // namespace Kans
