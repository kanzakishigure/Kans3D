#include "kspch.h"
#include "ScriptEngine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Physics/PhysicsWorld.h"
#include "Kans3D/Physics/TwoD/PhysicsWorld2D.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "Kans3D/Scene/Components.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Scene.h"
#include "../../../vendor/json/single_include/nlohmann/json.hpp"
#include "ScriptAgent.h"
#include "ScriptAnimation.h"
#include "ScriptInput.h"
#include "ScriptReferences.h"
#include "ScriptTimeline.h"
#include "ScriptUI.h"
#if defined(_WIN32)
#include <Windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif
#if KANS_HAS_DOTNET
#include <coreclr_delegates.h>
#include <hostfxr.h>
#include <nethost.h>
#endif

namespace Kans
{
    namespace
    {
        Scripting::ManagedApi                  s_Api;
        Scripting::NativeApi                   s_Native;
        Scripting::InitializeFn                s_Initialize  = nullptr;
        // Only the Play thread owns managed callbacks. Detached reader scenes must see no context.
        thread_local Scene*                    s_Scene       = nullptr;
        bool                                   s_Packaged       = false;
        bool                                   s_Initialized = false;
        bool                                   s_EditorCommands = false;
        ScriptBackend                          s_Backend     = ScriptBackend::Disabled;
        std::unordered_map<uint64_t, uint32_t> s_PhysicsMasks, s_EventMasks;
        uint64_t s_Rebuilds = 0, s_PhysicsTransitions = 0;
        bool                                   s_OrderDirty       = true;
        uint64_t                               s_FixedTransitions = 0;
        std::vector<uint64_t>                  s_UpdateOrder;
        std::string                            s_Error;
        uint64_t                               s_UpdateTransitions = 0;
        std::filesystem::path                  ExecutableDirectory()
        {
#if defined(_WIN32)
            std::vector<wchar_t> path(32768);
            auto                 length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
            return std::filesystem::path(std::wstring(path.data(), length)).parent_path();
#else
            return std::filesystem::canonical("/proc/self/exe").parent_path();
#endif
        }
        void* OpenLibrary(const std::filesystem::path& path)
        {
#if defined(_WIN32)
            return reinterpret_cast<void*>(LoadLibraryW(path.c_str()));
#else
            return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        }
        void* Symbol(void* library, const char* name)
        {
#if defined(_WIN32)
            return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
            return dlsym(library, name);
#endif
        }
        bool Fail(const std::string& message)
        {
            s_Error = message;
            CORE_WARN("Scripting disabled/error: {}", message);
            return false;
        }
#if KANS_HAS_DOTNET
        Scripting::InitializeFn
        HostedInitialize(const std::filesystem::path& assembly, const std::vector<std::byte>& bytes, bool packaged)
        {
            // Keep hostfxr and runtime delegates alive across engine shutdown/re-init.
            static Scripting::InitializeFn cached = nullptr;
            static bool                    privateHost = false;
            if (cached)
            {
                if (privateHost != packaged)
                    throw std::runtime_error("Cannot switch between installed and private .NET in one process");
                return cached;
            }
            privateHost = packaged;
#if defined(_WIN32)
            const auto host   = ExecutableDirectory() / "nethost.dll";
            auto       module = OpenLibrary(host);
            auto       locate =
                module ? reinterpret_cast<decltype(&get_hostfxr_path)>(Symbol(module, "get_hostfxr_path")) : nullptr;
            if (!locate)
                throw std::runtime_error("Cannot load " + host.u8string());
#else
            auto locate = &get_hostfxr_path;
#endif
            std::filesystem::path  root = ExecutableDirectory() / "dotnet";
            std::vector<char_t>    hostPath(32768);
            size_t                 size = hostPath.size();
            get_hostfxr_parameters parameters {sizeof(get_hostfxr_parameters), nullptr, root.c_str()};
            int                    status = -1;
            if (std::filesystem::is_directory(root))
                status = locate(hostPath.data(), &size, &parameters);
            if (packaged && (status != 0 || !std::filesystem::equivalent(
                                                root / "host/fxr",
                                                std::filesystem::path(hostPath.data()).parent_path().parent_path())))
                throw std::runtime_error("Missing private .NET runtime (hostfxr) in " + root.u8string());
            if (status != 0)
            {
                root.clear();
                size   = hostPath.size();
                status = locate(hostPath.data(), &size, nullptr);
            }
            if (status != 0)
                return nullptr;
            void* library = OpenLibrary(hostPath.data());
            if (!library)
                return nullptr;
            auto initialize = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(
                Symbol(library, "hostfxr_initialize_for_runtime_config"));
            auto getDelegate =
                reinterpret_cast<hostfxr_get_runtime_delegate_fn>(Symbol(library, "hostfxr_get_runtime_delegate"));
            auto close = reinterpret_cast<hostfxr_close_fn>(Symbol(library, "hostfxr_close"));
            if (!initialize || !getDelegate || !close)
                return nullptr;
            auto config = assembly;
            config.replace_extension(".runtimeconfig.json");
            hostfxr_initialize_parameters initParameters {
                sizeof(hostfxr_initialize_parameters), nullptr, root.empty() ? nullptr : root.c_str()};
            hostfxr_handle context = nullptr;
            status                 = initialize(config.c_str(), &initParameters, &context);
            if (status < 0 || !context)
                return nullptr;
            load_assembly_fn        load = nullptr;
            get_function_pointer_fn get  = nullptr;
            load_assembly_bytes_fn  memory = nullptr;
            status = bytes.empty() ? getDelegate(context, hdt_load_assembly, reinterpret_cast<void**>(&load)) :
                                     getDelegate(context, hdt_load_assembly_bytes, reinterpret_cast<void**>(&memory));
            if (status == 0)
                status = getDelegate(context, hdt_get_function_pointer, reinterpret_cast<void**>(&get));
            close(context);
            // .NET 8+ load_assembly loads into the default ALC. The older combined
            // load_assembly_and_get_function_pointer would create an isolated component ALC.
            if (status != 0 || !get ||
                (bytes.empty() ? (!load || load(assembly.c_str(), nullptr, nullptr) != 0) :
                                 (!memory || memory(bytes.data(), bytes.size(), nullptr, 0, nullptr, nullptr) != 0)))
                return nullptr;
#if defined(_WIN32)
            const char_t* type   = L"Kans.Interop.Host, ScriptCore";
            const char_t* method = L"Initialize";
#else
            const char_t* type   = "Kans.Interop.Host, ScriptCore";
            const char_t* method = "Initialize";
#endif
            status =
                get(type, method, UNMANAGEDCALLERSONLY_METHOD, nullptr, nullptr, reinterpret_cast<void**>(&cached));
            return status == 0 ? cached : nullptr;
        }
#endif
        void CollectUpdateTree(Scene* scene, Entity entity)
        {
            auto instance = s_PhysicsMasks.find(entity.GetUUID());
            if (instance != s_PhysicsMasks.end())
                s_UpdateOrder.push_back(instance->first);
            for (auto child : scene->GetChildren(entity))
                CollectUpdateTree(scene, child);
        }
        void CollectUpdateOrder(Scene* scene)
        {
            if (!s_OrderDirty)
                return;
            s_OrderDirty = false;
            s_UpdateOrder.clear();
            s_UpdateOrder.reserve(s_PhysicsMasks.size());
            for (auto entity : scene->GetRootEntities())
                CollectUpdateTree(scene, entity);
        }
        void CreateTree(Scene* scene, Entity entity)
        {
            if (entity.HasComponent<ScriptComponent>())
                ScriptEngine::OnCreateEntity(entity);
            for (auto child : scene->GetChildren(entity))
                CreateTree(scene, child);
        }
    } // namespace

    bool ScriptEngine::Init(const ScriptInitOptions& options)
    {
        s_Error.clear();
        if (s_Initialized)
        {
            if (options.Backend != s_Backend || options.Packaged != s_Packaged)
                return Fail("Stop the script engine before changing the backend.");
            return true;
        }
        s_Packaged = options.Packaged;
        s_Backend = options.Backend;
        if (s_Backend == ScriptBackend::Disabled)
            return Fail("backend unavailable (disabled by init option)");
        try
        {
            if (s_Backend == ScriptBackend::CoreCLR)
            {
#if KANS_HAS_DOTNET
                auto assembly =
                    options.CoreAssembly.empty() ? KansFileSystem::GetScriptAssemblyPath() : options.CoreAssembly;
                if (assembly.empty() || (options.CoreBytes.empty() && !std::filesystem::exists(assembly)))
                    return Fail("core assembly missing: " + assembly.u8string());
                if (s_Packaged && options.CoreBytes.empty())
                    return Fail("Missing ScriptCore in game package");
                s_Initialize = HostedInitialize(std::filesystem::absolute(assembly), options.CoreBytes, s_Packaged);
                if (!s_Initialize && s_Packaged)
                    return Fail("Cannot start private .NET. Check dotnet/shared/Microsoft.NETCore.App and "
                                "ScriptCore.runtimeconfig.json");
#else
                return Fail("dotnet was not available at configure time");
#endif
            }
            else
            {
                // NativeAOT runtime libraries cannot safely be unloaded. Keep each loaded
                // library mapped for process lifetime, just as we retain hosted CoreCLR.
                static std::unordered_map<std::filesystem::path, void*> libraries;
                const auto path = std::filesystem::absolute(options.AotLibrary);
                auto& library = libraries[path];
                if (!library)
                    library = OpenLibrary(path);
                if (!library)
                    return Fail("cannot load NativeAOT library: " + path.u8string());
                s_Initialize = reinterpret_cast<Scripting::InitializeFn>(Symbol(library, "kans_scripts_initialize"));
            }
            if (!s_Initialize)
                return Fail("runtime/bootstrap lookup failed");
            s_Native = ScriptAgent::CreateApi();
            if (options.Logger)
                s_Native.Log = options.Logger;
            if (options.KeyPressed)
                s_Native.IsKeyPressed = options.KeyPressed;
            s_Api = {};
            if (s_Initialize(&s_Native, sizeof(s_Native), &s_Api, sizeof(s_Api)) != 0 ||
                s_Api.Version != Scripting::ApiVersion || s_Api.Size != sizeof(s_Api) || !s_Api.CinematicField ||
                !s_Api.LoadAssemblyBytes)
                return Fail("function table ABI mismatch");
            s_EditorCommands = options.EditorCommands && s_Backend == ScriptBackend::CoreCLR;
            s_Initialized = true;
            return true;
        }
        catch (const std::exception& error)
        {
            return Fail(error.what());
        }
    }
    void ScriptEngine::ShutDown()
    {
        if (s_Initialized)
        {
            OnRuntimeEnd();
            s_Api.Shutdown();
        }
        s_EditorCommands = false;
        s_Initialized = false;
        s_Api         = {};
        s_Initialize  = nullptr;
    }
    bool ScriptEngine::IsInitialized() { return s_Initialized; }
    bool ScriptEngine::LoadAppAssembly(const std::filesystem::path& path)
    {
        if (!s_Initialized)
            return Fail("backend is not initialized");
        if (s_Packaged)
            return Fail("Packaged games cannot load loose scripts");
        if (s_Backend == ScriptBackend::NativeAot)
            return Fail("NativeAOT uses linked scripts; assembly loading is unsupported");
        if (s_Scene)
            return Fail("assembly loading is forbidden during Play");
        return s_Api.LoadAssembly(std::filesystem::absolute(path).u8string().c_str()) == 0 ||
               Fail("user assembly load failed; previous registry retained");
    }
    bool ScriptEngine::LoadAppAssemblyBytes(const std::map<std::string, std::vector<std::byte>>& assemblies)
    {
        if (!s_Initialized || s_Backend != ScriptBackend::CoreCLR || s_Scene)
            return Fail("Assembly loading requires an idle CoreCLR host");
        if (assemblies.empty() || assemblies.size() > INT32_MAX)
            return Fail("Invalid assembly count");
        std::vector<const char*> names;
        std::vector<const void*> data;
        std::vector<int32_t>     lengths;
        for (const auto& [name, bytes] : assemblies)
        {
            if (name.empty() || name.find('\0') != std::string::npos || bytes.empty() || bytes.size() > INT32_MAX)
                return Fail("Invalid assembly");
            names.push_back(name.c_str());
            data.push_back(bytes.data());
            lengths.push_back(int32_t(bytes.size()));
        }
        return s_Api.LoadAssemblyBytes(names.data(), data.data(), lengths.data(), int32_t(names.size())) == 0 ||
               Fail("Cannot load game scripts");
    }
    bool ScriptEngine::ReloadAppAssembly()
    {
        if (!s_Initialized)
            return Fail("backend is not initialized");
        if (s_Packaged)
            return Fail("Packaged games cannot reload scripts");
        if (s_Backend == ScriptBackend::NativeAot)
            return Fail("NativeAOT reload is unsupported");
        if (s_Api.ReloadAssembly() != 0)
            return Fail("reload failed; previous assembly retained");
        return true;
    }
    static void VisitScriptReferences(ScriptComponent& scripts, const std::function<void(nlohmann::json&)>& update)
    {
        auto visit = [&](auto&& self, nlohmann::json& node) -> void {
            if (node.is_object() && node.contains("$entity") && node["$entity"].is_number_unsigned())
                update(node);
            else if (node.is_structured())
                for (auto& child : node)
                    self(self, child);
        };
        for (auto& entry : scripts.Entries)
            for (auto& [key, value] : entry.Fields)
            {
                if (value.find("$entity") == std::string::npos)
                    continue;
                auto node = nlohmann::json::parse(value, nullptr, false);
                if (!node.is_discarded())
                {
                    visit(visit, node);
                    value = node.dump();
                }
            }
    }

    void ScriptComponent::RemapEntities(const std::function<uint64_t(uint64_t)>& remap)
    {
        VisitScriptReferences(*this, [&](auto& node) { node["$entity"] = remap(node["$entity"].template get<uint64_t>()); });
    }

    void RemapScriptSlots(ScriptComponent& scripts, const ScriptSlotMap& slots)
    {
        VisitScriptReferences(scripts, [&](nlohmann::json& node) {
            if (!node.contains("slot") || !node["slot"].is_number_unsigned()) return;
            auto found = slots.find({node["$entity"].get<uint64_t>(),node["slot"].get<uint64_t>()});
            if (found != slots.end()) node["slot"] = found->second;
        });
    }

    uint64_t ScriptEngine::CinematicField(uint64_t                handle,
                                          uint64_t                owner,
                                          uint64_t                slot,
                                          const char*             path,
                                          const char*             type,
                                          const Scripting::Value* value)
    {
        return s_Initialized && s_Scene ? s_Api.CinematicField(handle, owner, slot, path, type, value) : 0;
    }
    namespace
    {
        thread_local const ScriptEngine::AgentOperation* agentOperation = nullptr;
        thread_local uint64_t                            agentHandle    = 0;
        thread_local std::string                         agentReply;
    } // namespace

    std::string ScriptEngine::AgentCommand(const std::string& request, const AgentOperation& operation)
    {
        if (agentOperation || !s_EditorCommands || s_Scene)
            return {};
        struct Scope
        {
            ~Scope()
            {
                agentOperation = nullptr;
                std::string().swap(agentReply);
            }
        } scope;
        agentOperation = &operation;
        return ProjectCommand("agent:" + std::to_string(++agentHandle) + ":" + request);
    }

    int32_t KANS_SCRIPT_CALL ScriptEngine::AgentCall(uint64_t handle, const char* input, char* output, int32_t capacity)
    {
        if (!agentOperation || handle != agentHandle)
            return -1;
        if (!input)
            return 0;
        try
        {
            if (!output)
            {
                agentReply = (*agentOperation)(input);
                if (agentReply.size() > 8 * 1024 * 1024)
                    return -1;
            }
            else if (capacity >= 0 && size_t(capacity) == agentReply.size())
                std::memcpy(output, agentReply.data(), agentReply.size());
            else
                return -1;
            return int32_t(agentReply.size());
        }
        catch (...)
        {
            return -1;
        }
    }

    std::string ScriptEngine::ProjectCommand(const std::string& key)
    {
        if (!s_Initialized || !s_Api.ProjectCommand)
            return {};
        const auto bytes = s_Api.ProjectCommand(key.c_str(), nullptr, 0);
        if (bytes <= 0 || bytes > 8 * 1024 * 1024)
            return {};
        std::string reply(bytes, '\0');
        if (s_Api.ProjectCommand(key.c_str(), reply.data(), bytes) != bytes)
            return {};
        return reply;
    }

    std::string ScriptEngine::Fields(uint64_t owner, uint64_t slot, const std::string& name, const char* values)
    {
        if (!s_Initialized || !s_Api.Fields)
            return {};
        std::string buffer(values ? 0 : 4096, '\0');
        auto read = [&] { return s_Api.Fields(owner, slot, name.c_str(), values, buffer.data(), int32_t(buffer.size())); };
        int size = read();
        if (size > int(buffer.size()))
        {
            buffer.resize(size);
            size = read();
        }
        if (size <= 0 || size > int(buffer.size()))
            return {};
        buffer.resize(size);
        return buffer;
    }

    bool ScriptEngine::EntityClassExists(const std::string& name)
    {
        return s_Initialized && s_Api.ClassExists(name.c_str()) != 0;
    }
    std::vector<std::string> ScriptEngine::GetEntityClasses(bool includeComponents)
    {
        std::vector<std::string> result;
        if (!s_Initialized)
            return result;
        int count = s_Api.ClassCount();
        for (int i = 0; i < count; ++i)
        {
            int size = s_Api.ClassName(i, nullptr, 0);
            if (size <= 0)
                continue;
            std::string name(size, '\0');
            if (s_Api.ClassName(i, name.data(), size) == size)
            {
                name.pop_back();
                if (includeComponents || s_Api.ClassExists(name.c_str()) == 1)
                    result.push_back(std::move(name));
            }
        }
        return result;
    }
    void ScriptEngine::OnRuntimeStart(Scene* scene)
    {
        KANS_PROFILE_SCOPE("Managed runtime start and create callbacks");
        if (!s_Initialized || s_Scene)
            return;
        ScriptUI::Reset();
        ScriptAnimation::Reset();
        ScriptTimeline::Reset();
        scene->UI().Reset();
        s_Scene = scene;
        SceneEvent(0, 0, 0, scene->RuntimePath.c_str(), scene->GetName().c_str());
        s_Api.SetPlaying(1);
        BindScene(scene);
        SceneEvent(3, 0, 1, scene->RuntimePath.c_str(), scene->GetName().c_str());
    }

    void ScriptEngine::SceneEvent(int kind, uint64_t ticket, float progress, const char* path, const char* detail)
    {
        if (s_Scene && s_Api.SceneEvent)
            s_Api.SceneEvent(kind, ticket, progress, path, detail);
    }

    void ScriptEngine::BindScene(Scene* scene)
    {
        if (s_Scene != scene)
            return;
        for (auto entity : scene->GetRootEntities())
            CreateTree(scene, entity);
        HierarchyChanged(*scene);
    }
    void ScriptEngine::OnRuntimeEnd()
    {
        KANS_PROFILE_SCOPE("Managed runtime stop and destroy callbacks");
        if (s_Initialized)
            s_Api.SetPlaying(0);
        ScriptUI::Reset();
        ScriptAnimation::Reset();
        ScriptTimeline::Reset();
        if (s_Scene)
            s_Scene->UI().Reset();
        ScriptInput::Reset();
        s_PhysicsMasks.clear();
        s_EventMasks.clear();
        s_OrderDirty = true;
        s_Scene      = nullptr;
    }
    void ScriptEngine::SetPhysicsMask(uint64_t id, uint32_t mask)
    {
        // Event subscriptions can target entities without script components.
        if (mask & (1u << 31))
        {
            mask &= 0x1fe;
            if (mask)
                s_EventMasks[id] = mask;
            else
                s_EventMasks.erase(id);
            return;
        }
        auto it = s_PhysicsMasks.find(id);
        if (it != s_PhysicsMasks.end())
            it->second = mask;
    }
    void ScriptEngine::RecordRebuild() { ++s_Rebuilds; }
    uint64_t ScriptEngine::GetRebuildCount() { return s_Rebuilds; }
    uint64_t ScriptEngine::GetPhysicsTransitionCount() { return s_PhysicsTransitions; }

    const std::vector<uint64_t>& ScriptEngine::ScriptOrder()
    {
        CollectUpdateOrder(s_Scene);
        return s_UpdateOrder;
    }

    void ScriptEngine::HierarchyChanged(Scene& scene, uint64_t moved)
    {
        if (s_Scene != &scene || !s_Initialized)
            return;
        // A clone is parented before its script instances are bound.
        auto live = [&](auto&& self, uint64_t id) -> bool {
            if (s_PhysicsMasks.count(id))
                return true;
            auto entity = scene.GetEntityByUUID(id);
            for (auto child : entity.GetComponent<RelationshipComponent>().Children)
                if (self(self, child))
                    return true;
            return false;
        };
        if (moved && !live(live, moved))
            return;
        s_OrderDirty = true;
        CollectUpdateOrder(&scene);
        s_Api.Sync(s_UpdateOrder.data(), int32_t(s_UpdateOrder.size()));
    }
    uint64_t ScriptEngine::GetFixedTransitionCount() { return s_FixedTransitions; }
    void     ScriptEngine::OnCreateEntity(Entity entity)
    {
        if (!s_Initialized || !s_Scene || s_PhysicsMasks.count(entity.GetUUID()))
            return;
        auto handle = uint64_t(entity.GetUUID());
        for (const auto& entry : entity.GetComponent<ScriptComponent>().Entries)
        {
            if (s_Api.Create(handle, entry.ClassName.c_str(), entry.InstanceID, entry.Enabled) && !entry.Fields.empty())
                Fields(handle, entry.InstanceID, entry.ClassName, nlohmann::json(entry.Fields).dump().c_str());
        }
        s_PhysicsMasks.emplace(handle, 0);
        s_OrderDirty = true;
    }
    void ScriptEngine::OnDestroyEntity(Entity entity)
    {
        if (!s_Initialized || !s_Scene)
            return;
        // Notify before tearing down children so the host can order the entire subtree.
        auto id = uint64_t(entity.GetUUID());
        if (s_PhysicsMasks.erase(id))
            s_OrderDirty = true;
        s_Api.Destroy(id, !entity.GetComponent<RelationshipComponent>().Children.empty());
        s_EventMasks.erase(id);
    }
    static bool WantsSignal(uint64_t id, uint32_t bit)
    {
        auto script = s_PhysicsMasks.find(id);
        if (script != s_PhysicsMasks.end() && (script->second & bit))
            return true;
        auto event = s_EventMasks.find(id);
        return event != s_EventMasks.end() && (event->second & bit);
    }
    static float s_PhysicsDeltaTime = 1.f / 60;
    float        ScriptEngine::GetPhysicsDeltaTime() { return s_PhysicsDeltaTime; }
    void         ScriptEngine::SpriteEvent(uint64_t id, const SpriteClock& p, const SpriteCue* event)
    {
        if (s_Initialized && s_Scene && s_Api.SpriteEvent)
            s_Api.SpriteEvent(id,
                              p.Clip->Name.c_str(),
                              int32_t(p.Frame),
                              event ? event->Name.c_str() : nullptr,
                              event && event->Number ? *event->Number : NAN,
                              event ? event->Text.c_str() : nullptr);
    }
    void         RefreshScriptMaterials(RenderWorld&);
    void         ScriptEngine::OnUpdate(TimeStep ts)
    {
        KANS_PROFILE_SCOPE("Script update");
        if (s_Initialized && s_Scene)
        {
            RefreshScriptMaterials(s_Scene->GetRenderWorld());
            ScriptUI::BeginFrame();
            ScriptAnimation::BeginFrame();
            ScriptTimeline::BeginFrame();
            ++s_UpdateTransitions;
            CollectUpdateOrder(s_Scene);
            s_PhysicsDeltaTime = float(ts);
            {
                KANS_PROFILE_SCOPE("Managed on-update callbacks");
                s_Api.Update(s_UpdateOrder.data(), int32_t(s_UpdateOrder.size()), float(ts));
            }
#ifdef TRACY_ENABLE
            if (KANS_PROFILE_CONNECTED())
            {
                KANS_PROFILE_PLOT("Managed gen 0 collections", int64_t(s_Api.CollectionCount(0)));
                KANS_PROFILE_PLOT("Managed gen 1 collections", int64_t(s_Api.CollectionCount(1)));
                KANS_PROFILE_PLOT("Managed gen 2 collections", int64_t(s_Api.CollectionCount(2)));
            }
#endif
        }
    }
    void ScriptEngine::OnFixedUpdate(Scene& scene, float dt)
    {
        if (!s_Initialized || s_Scene != &scene)
            return;
        CollectUpdateOrder(&scene);
        const auto previous = s_PhysicsDeltaTime;
        s_PhysicsDeltaTime  = dt;
        {
            KANS_PROFILE_SCOPE("Managed fixed-update callbacks");
            ++s_FixedTransitions;
            ScriptInput::Fixed(true);
            s_Api.FixedUpdate(s_UpdateOrder.data(), int32_t(s_UpdateOrder.size()), dt);
            ScriptInput::Fixed(false);
        }
        s_PhysicsDeltaTime = previous;
    }
    void ScriptEngine::OnPhysicsEvent2D(Scene& scene, Event2D phase, const Contact2D& hit)
    {
        if (!s_Initialized || s_Scene != &scene)
            return;
        const bool broken = phase == Event2D::Break;
        const uint32_t bit = 1u << (broken ? 18 : (hit.Trigger ? 15 : 12) + int(phase));
        auto send = [&](uint64_t id, uint64_t other, bool reverse, int first) {
            if (!WantsSignal(id, bit))
                return;
            auto entity = scene.GetEntityByUUID(id);
            if (!entity || !scene.IsEntityActive(entity))
                return;
            thread_local std::vector<Scripting::PhysicsContactData> points;
            points.resize(hit.Points);
            float sign = reverse ? 1.f : -1.f;
            for (int i = 0; i < hit.Points; ++i)
            {
                auto& point = points[i];
                const auto& source = hit.Contacts[i];
                point.Position = {source.Position.x, source.Position.y, 0};
                point.Normal = {sign * source.Normal.x, sign * source.Normal.y, 0};
                point.Impulse.X = source.Impulse;
                point.ColliderA = reverse ? source.ColliderB : source.ColliderA;
                point.ColliderB = reverse ? source.ColliderA : source.ColliderB;
            }
            Scripting::PhysicsEventData data;
            data.Other = other;
            if (hit.Points)
            {
                data.Collider = points[first].ColliderA;
                data.OtherCollider = points[first].ColliderB;
            }
            data.Contacts = points.data();
            data.Count = hit.Points;
            data.Impulse.X = hit.Impulse;
            data.Phase = int(phase);
            data.Trigger = hit.Trigger ? 3 : 2;
            ++s_PhysicsTransitions;
            s_Api.PhysicsEvent(id, &data);
        };
        auto dispatch = [&](uint64_t body, uint64_t other, bool reverse) {
            send(body, other, reverse, 0);
            auto owner = [&](int i) { return reverse ? hit.Contacts[i].ColliderB : hit.Contacts[i].ColliderA; };
            for (int i = 0; i < hit.Points; ++i)
            {
                auto id = owner(i);
                if (id == body)
                    continue;
                int j = 0;
                while (j < i && owner(j) != id)
                    ++j;
                if (i == j)
                    send(id, other, reverse, i);
            }
        };
        dispatch(hit.A, hit.B, false);
        if (!broken)
            dispatch(hit.B, hit.A, true);
    }
    void ScriptEngine::OnPhysicsEvent(Scene& scene, const PhysicsPairEvent& pair, bool trigger)
    {
        if (!s_Initialized || s_Scene != &scene)
            return;
        auto dispatch = [&](bool reverse) {
            UUID           body  = reverse ? pair.BodyB : pair.BodyA;
            UUID           other = reverse ? pair.BodyA : pair.BodyB;
            std::set<UUID> recipients {body};
            for (auto [a, b] : pair.Colliders)
                recipients.insert(reverse ? b : a);
            for (auto id : recipients)
            {
                auto entity   = scene.GetEntityByUUID(id);
                const auto bit = 1u << (uint32_t(pair.Phase) + (trigger ? 4 : 1));
                if (!WantsSignal(id, bit) ||
                    !entity || !scene.IsEntityActive(entity))
                    continue;
                if (!trigger && entity.HasComponent<RagdollComponent>() &&
                    glm::length(pair.TotalImpulse) < entity.GetComponent<RagdollComponent>().ImpactThreshold)
                    continue;
                // One reusable native contact buffer. Borrowed only for this synchronous call, never retained by C#.
                static thread_local std::vector<Scripting::PhysicsContactData> contacts;
                contacts.clear();
                float sign   = reverse ? -1.f : 1.f;
                auto  vector = [](glm::vec3 v) { return Scripting::Vector3 {v.x, v.y, v.z}; };
                for (const auto& c : pair.Contacts)
                {
                    contacts.push_back({vector(c.Position),
                                        vector(c.Normal * sign),
                                        vector(c.Impulse * sign),
                                        c.Separation,
                                        uint64_t(reverse ? c.ColliderB : c.ColliderA),
                                        uint64_t(reverse ? c.ColliderA : c.ColliderB)});
                    const auto& bone      = reverse ? c.BoneB : c.BoneA;
                    const auto& otherBone = reverse ? c.BoneA : c.BoneB;
                    Scripting::CopyPhysicsBoneName(contacts.back().BoneName, bone);
                    Scripting::CopyPhysicsBoneName(contacts.back().OtherBoneName, otherBone);
                }
                Scripting::PhysicsEventData data;
                data.Other         = other;
                data.Collider      = reverse ? pair.ColliderB : pair.ColliderA;
                data.OtherCollider = reverse ? pair.ColliderA : pair.ColliderB;
                for (auto [a, b] : pair.Colliders)
                    if ((reverse ? b : a) == id)
                    {
                        data.Collider      = id;
                        data.OtherCollider = reverse ? a : b;
                        break;
                    }
                data.Impulse          = vector(pair.TotalImpulse * sign);
                data.RelativeVelocity = vector(pair.RelativeVelocity * sign);
                data.Contacts         = contacts.data();
                data.Count            = int32_t(contacts.size());
                data.Phase            = int32_t(pair.Phase);
                data.Trigger          = trigger;
                data.Removed          = pair.Removed;
                ++s_PhysicsTransitions;
                s_Api.PhysicsEvent(id, &data);
            }
        };
        dispatch(false);
        dispatch(true);
    }
    void ScriptEngine::OnControllerHit(Scene& scene, UUID id, const ControllerColliderHit& h)
    {
        if (!s_Initialized || s_Scene != &scene)
            return;
        auto e  = scene.GetEntityByUUID(id);
        if (!e || !scene.IsEntityActive(e) || !WantsSignal(id, 1u << 7))
            return;
        auto                         v = [](glm::vec3 p) { return Scripting::Vector3 {p.x, p.y, p.z}; };
        Scripting::ControllerHitData data {uint64_t(h.ColliderEntity),
                                           uint64_t(h.BodyEntity),
                                           v(h.Point),
                                           v(h.Normal),
                                           v(h.MoveDirection),
                                           h.MoveLength};
        ++s_PhysicsTransitions;
        s_Api.ControllerHit(id, &data);
    }
    void ScriptEngine::OnJointBreak(Scene& scene, const JointBreakEvent& event)
    {
        if (!s_Initialized || s_Scene != &scene)
            return;
        auto e  = scene.GetEntityByUUID(event.Entity);
        if (!e || !scene.IsEntityActive(e) || !WantsSignal(event.Entity, 1u << 8))
            return;
        ++s_PhysicsTransitions;
        s_Api.JointBreak(event.Entity, event.Entity);
    }
    Scene*             ScriptEngine::GetSceneContext() { return s_Scene; }
    uint64_t           ScriptEngine::GetUpdateTransitionCount() { return s_UpdateTransitions; }
    int64_t            ScriptEngine::GetManagedAllocatedBytes() { return s_Initialized ? s_Api.AllocatedBytes() : -1; }
    int                ScriptEngine::LastUnloadCollected() { return s_Initialized ? s_Api.LastUnloadCollected() : -1; }
    const std::string& ScriptEngine::GetLastError() { return s_Error; }
    bool               ScriptEngine::CheckApiCompatibility(uint32_t version, int nativeSize, int managedSize)
    {
        if (!s_Initialize)
            return false;
        auto native    = s_Native;
        native.Version = version;
        Scripting::ManagedApi managed;
        return s_Initialize(&native, nativeSize, &managed, managedSize) == 0;
    }
} // namespace Kans
