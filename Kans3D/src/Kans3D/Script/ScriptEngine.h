#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Kans3D/Core/TimeStep.h"
#include "Kans3D/Core/UUID.h"
#include "Interop/ScriptInterop.h"

namespace Kans
{
    class Entity;
    class Scene;
    struct PhysicsPairEvent;
    struct Contact2D;
    enum class Event2D;
    struct ControllerColliderHit;
    struct JointBreakEvent;
    enum class ScriptBackend
    {
        CoreCLR,
        NativeAot,
        Disabled
    };
    struct ScriptInitOptions
    {
        ScriptBackend         Backend = ScriptBackend::CoreCLR;
        std::filesystem::path CoreAssembly;
        std::filesystem::path AotLibrary;
        // Optional logger/input adapters for headless consumers. Native callbacks must not throw.
        void(KANS_SCRIPT_CALL* Logger)(int32_t, const char*) = nullptr;
        int32_t(KANS_SCRIPT_CALL* KeyPressed)(int32_t)       = nullptr;
        bool                     EditorCommands              = false;
        std::vector<std::byte>   CoreBytes;
        bool                     Packaged = false;
        static ScriptInitOptions Editor()
        {
            ScriptInitOptions options;
            options.EditorCommands = true;
            return options;
        }
    };

    // Runtime lookup: first <executable directory>/dotnet (nethost hostfxr path lookup
    // AND hostfxr_initialize_parameters.dotnet_root), then nethost's system installation.
    // CoreCLR and the default-context API assembly live for the process lifetime. Shutdown
    // releases script instances and collectible user contexts; re-init reuses CoreCLR.
    // API calls, scene callbacks and reload run on the engine's main thread.
    class ScriptEngine
    {
    public:
        static bool                     Init(const ScriptInitOptions& options = {});
        static void                     ShutDown();
        static bool                     IsInitialized();
        static bool                     LoadAppAssembly(const std::filesystem::path& path);
        static bool LoadAppAssemblyBytes(const std::map<std::string, std::vector<std::byte>>& assemblies);
        static bool                     ReloadAppAssembly();
        static std::string ProjectCommand(const std::string& key);
        using AgentOperation = std::function<std::string(const std::string&)>;
        static std::string              AgentCommand(const std::string& request, const AgentOperation& operation = {});
        static int32_t KANS_SCRIPT_CALL AgentCall(uint64_t handle, const char* input, char* output, int32_t capacity);
        static uint64_t                 CinematicField(uint64_t                handle,
                                                       uint64_t                owner,
                                                       uint64_t                slot,
                                                       const char*             path,
                                                       const char*             type,
                                                       const Scripting::Value* value);
        static std::string Fields(uint64_t owner, uint64_t slot, const std::string& name, const char* values = nullptr);
        static bool                     EntityClassExists(const std::string& name);
        static std::vector<std::string> GetEntityClasses(bool includeComponents = false);
        static void                     OnRuntimeStart(Scene* scene);
        static void                     OnRuntimeEnd();
        static void SceneEvent(int kind, uint64_t ticket, float progress, const char* path, const char* detail);
        static void BindScene(Scene* scene);
        static void                     HierarchyChanged(Scene& scene, uint64_t moved = 0);
        static void                     SetPhysicsMask(uint64_t id, uint32_t mask);
        static const std::vector<uint64_t>& ScriptOrder();
        static void                     RecordRebuild();
        static uint64_t                 GetRebuildCount();
        static uint64_t                 GetPhysicsTransitionCount();
        static uint64_t                 GetFixedTransitionCount();
        static void                     OnCreateEntity(Entity entity);
        static void                     OnDestroyEntity(Entity entity);
        static void                     SpriteEvent(uint64_t id, const struct SpriteClock&, const struct SpriteCue*);
        static void                     OnUpdate(TimeStep ts);
        static void                     OnFixedUpdate(Scene&, float);
        static void                     OnControllerHit(Scene&, UUID, const ControllerColliderHit&);
        static void                     OnJointBreak(Scene&, const JointBreakEvent&);
        static float                    GetPhysicsDeltaTime();
        static void                     OnPhysicsEvent2D(Scene&, Event2D, const Contact2D&);
        static void                     OnPhysicsEvent(Scene&, const PhysicsPairEvent&, bool trigger);
        static Scene*                   GetSceneContext();
        static uint64_t                 GetUpdateTransitionCount();
        static int64_t                  GetManagedAllocatedBytes();
        static int                      LastUnloadCollected();
        static const std::string&       GetLastError();
        // Exercises the actual bootstrap validator without replacing the active API table.
        static bool CheckApiCompatibility(uint32_t version, int nativeSize, int managedSize);
    };
} // namespace Kans
