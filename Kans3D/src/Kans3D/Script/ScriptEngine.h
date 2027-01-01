#pragma once
#include "Kans3D/Core/Base/Api.h"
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
        static KANS_API bool Init(const ScriptInitOptions& options = {});
        static KANS_API void ShutDown();
        static KANS_API bool IsInitialized();
        static KANS_API bool LoadAppAssembly(const std::filesystem::path& path);
        static KANS_API bool LoadAppAssemblyBytes(const std::map<std::string, std::vector<std::byte>>& assemblies);
        static KANS_API bool ReloadAppAssembly();
        static KANS_API std::string ProjectCommand(const std::string& key);
        using AgentOperation = std::function<std::string(const std::string&)>;
        static KANS_API std::string AgentCommand(const std::string& request, const AgentOperation& operation = {});
        static KANS_API int32_t KANS_SCRIPT_CALL AgentCall(uint64_t    handle,
                                                           const char* input,
                                                           char*       output,
                                                           int32_t     capacity);
        static KANS_API uint64_t                 CinematicField(uint64_t                handle,
                                                                uint64_t                owner,
                                                                uint64_t                slot,
                                                                const char*             path,
                                                                const char*             type,
                                                                const Scripting::Value* value);
        static KANS_API                          std::string
        Fields(uint64_t owner, uint64_t slot, const std::string& name, const char* values = nullptr);
        static KANS_API bool EntityClassExists(const std::string& name);
        static KANS_API std::vector<std::string> GetEntityClasses(bool includeComponents = false);
        static KANS_API void                     OnRuntimeStart(Scene* scene);
        static KANS_API void                     OnRuntimeEnd();
        static KANS_API void
        SceneEvent(int kind, uint64_t ticket, float progress, const char* path, const char* detail);
        static KANS_API void  BindScene(Scene* scene);
        static KANS_API void  HierarchyChanged(Scene& scene, uint64_t moved = 0);
        static KANS_API void  SetPhysicsMask(uint64_t id, uint32_t mask);
        static KANS_API const std::vector<uint64_t>& ScriptOrder();
        static KANS_API void                         RecordRebuild();
        static KANS_API uint64_t                     GetRebuildCount();
        static KANS_API uint64_t                     GetPhysicsTransitionCount();
        static KANS_API uint64_t                     GetFixedTransitionCount();
        static KANS_API void                         OnCreateEntity(Entity entity);
        static KANS_API void                         OnDestroyEntity(Entity entity);
        static KANS_API void     SpriteEvent(uint64_t id, const struct SpriteClock&, const struct SpriteCue*);
        static KANS_API void     OnUpdate(TimeStep ts);
        static KANS_API void     OnFixedUpdate(Scene&, float);
        static KANS_API void     OnControllerHit(Scene&, UUID, const ControllerColliderHit&);
        static KANS_API void     OnJointBreak(Scene&, const JointBreakEvent&);
        static KANS_API float    GetPhysicsDeltaTime();
        static KANS_API void     OnPhysicsEvent2D(Scene&, Event2D, const Contact2D&);
        static KANS_API void     OnPhysicsEvent(Scene&, const PhysicsPairEvent&, bool trigger);
        static KANS_API Scene*   GetSceneContext();
        static KANS_API uint64_t GetUpdateTransitionCount();
        static KANS_API int64_t  GetManagedAllocatedBytes();
        static KANS_API int      LastUnloadCollected();
        static KANS_API const std::string& GetLastError();
        // Exercises the actual bootstrap validator without replacing the active API table.
        static KANS_API bool CheckApiCompatibility(uint32_t version, int nativeSize, int managedSize);
    };
} // namespace Kans
