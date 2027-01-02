#include "PluginModule.h"
#include <algorithm>
#include <cstdio>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/WindowStartup.h"
#include "Kans3D/RHI/PipelineDiagnostics.h"
#include "Kans3D/Renderer/Features/RenderFeatureOutput.h"
#include "Kans3D/Renderer/RenderFrame.h"
#include "Kans3D/Renderer/Shading/Library/ShaderLibrary.h"
#include "PluginBinary.h"

namespace Kans
{
    namespace
    {
        void ReportShutdown(const std::string& module, const char* reason)
        {
            if (Log::GetCoreLogger())
                CORE_ERROR("Plugin {} failed to shut down: {}", module, reason);
            else
                std::fprintf(stderr, "Plugin %s failed to shut down: %s\n", module.c_str(), reason);
        }

        // Copies of callbacks and importer handles can outlive the project.
        template<class T>
        struct PluginObject
        {
            std::shared_ptr<void> Library;
            T                     Object;
        };

        class PipelinePreparation final : public RenderFeature
        {
        public:
            std::vector<std::pair<std::string, PluginPipelineBuilder>> Builders;
            std::set<std::tuple<uint64_t, bool, bool, bool, bool, AntiAliasing, uint32_t, uint32_t, uint32_t>> Views;
            const std::atomic<bool>* Closed = nullptr;

            bool RunsAt(RenderExtensionPoint) const override { return false; }
            void AddPasses(RenderExtensionPoint, const RenderFeatureContext&) override {}

            void Prepare(RenderView& view, RenderFrame& frame) override
            {
                if (Builders.empty() ||
                    !Views.emplace(uint64_t(view.Scene.sceneCamera.SourceEntity), view.LightweightCapture,
                                   view.LinearCapture, view.PostOnly, view.SkipPostEffects, view.EffectiveAA,
                                   frame.Samples, view.Viewport.x, view.Viewport.y).second)
                    return;
                auto device = GetRenderFeatureDevice(frame);
                std::vector<std::future<void>> jobs;
                auto cancelled = std::make_shared<std::atomic<bool>>(false);
                auto poll = [&] {
                    StartupEvents::Poll();
                    if (Closed && Closed->load())
                    {
                        *cancelled = true;
                        throw OpeningCancelled {};
                    }
                };
                std::exception_ptr failure;
                bool closed = false;
                auto stop = [&] {
                    *cancelled = true;
                    try
                    {
                        throw;
                    }
                    catch (const OpeningCancelled&)
                    {
                        closed = true;
                    }
                    catch (...)
                    {
                        failure = std::current_exception();
                    }
                };
                try
                {
                    for (const auto& builder : Builders)
                    {
                        poll();
                        const auto& name = builder.first;
                        PluginPipelines descriptions;
                        try
                        {
                            builder.second(view, frame, descriptions);
                        }
                        catch (const std::exception& error)
                        {
                            throw std::runtime_error("Plugin " + name + " failed to announce pipelines: " + error.what());
                        }
                        catch (...)
                        {
                            throw std::runtime_error("Plugin " + name + " failed to announce pipelines");
                        }
                        auto queue = [&](auto& list, auto create) {
                            for (auto& desc : list)
                            {
                                poll();
                                auto task = std::make_shared<std::packaged_task<void()>>(
                                    [device, cancelled, create, plugin = name, description = std::move(desc)]() mutable {
                                        auto pipeline = std::move(description);
                                        if (cancelled->load())
                                            return;
                                        ShaderCookingScope preparing;
                                        PluginPipelineScope announced;
                                        const auto label = "Plugin " + plugin + " pipeline " + pipeline.DebugName;
                                        try
                                        {
                                            if (!((*device).*create)(pipeline))
                                                throw std::runtime_error("empty pipeline");
                                        }
                                        catch (const std::exception& error)
                                        {
                                            throw std::runtime_error(label + " failed: " + error.what());
                                        }
                                        catch (...)
                                        {
                                            throw std::runtime_error(label + " failed");
                                        }
                                    });
                                jobs.push_back(task->get_future());
                                device->QueueRayCompilation([task] { (*task)(); });
                            }
                        };
                        queue(descriptions.Graphics, &RenderHardware::Device::CreatePipeline);
                        queue(descriptions.Compute, &RenderHardware::Device::CreateComputePipeline);
                        queue(descriptions.RayTracing, &RenderHardware::Device::CreateRayTracingPipeline);
                    }
                }
                catch (...)
                {
                    stop();
                }
                // A packaged task's future does not join its worker on destruction.
                for (auto& job : jobs)
                {
                    try
                    {
                        while (!*cancelled && job.wait_for(std::chrono::milliseconds(4)) != std::future_status::ready)
                            poll();
                    }
                    catch (...)
                    {
                        stop();
                    }
                    try
                    {
                        job.get();
                    }
                    catch (const std::exception& error)
                    {
                        if (Log::GetCoreLogger())
                            CORE_ERROR("{}", error.what());
                        if (!failure)
                            failure = std::current_exception();
                    }
                    catch (...)
                    {
                        if (!failure)
                            failure = std::current_exception();
                    }
                }
                if (failure)
                    std::rethrow_exception(failure);
                if (closed)
                    throw OpeningCancelled {};
            }
        };

        std::function<void()> KeepCallback(std::shared_ptr<void> library, std::function<void()> callback)
        {
            return [state = PluginObject<std::function<void()>> {std::move(library), std::move(callback)}] {
                state.Object();
            };
        }

        std::map<std::string, PluginTimelineProperty>& TimelinePaths()
        {
            static std::map<std::string, PluginTimelineProperty> paths;
            return paths;
        }
    } // namespace
    PluginModuleEntry FindCompiledModule(const DiscoveredPlugin& plugin, const std::string& module,
                                         const std::vector<PluginModuleRegistration>& modules)
    {
        for (const auto& m : modules)
            if (m.Plugin == plugin.Manifest.Name && m.Name == module && m.Type == plugin.Manifest.Type && m.Register &&
                (m.Directory.empty() || !plugin.ProjectOwned || m.Directory == plugin.Directory) &&
                (m.Version.empty() || m.Version == plugin.Manifest.Version))
                return m.Register;
        return nullptr;
    }

    PluginHost::~PluginHost() { Shutdown(); }
    PluginHost::ModuleState& PluginHost::Current()
    {
        if (m_Modules.empty())
            throw std::runtime_error("Plugin registration outside a module");
        return m_Modules.back();
    }
    std::optional<AssetError> PluginHost::Start(const PluginResolution&                      resolution,
                                                const std::vector<PluginModuleRegistration>& modules,
                                                bool                                         editor,
                                                const std::atomic<bool>*                     cancelled,
                                                bool                                         allowProjectBinaries)
    {
        if (!m_Modules.empty())
            return AssetError {AssetErrorCode::InvalidArgument, "Plugin host already started"};
        auto cancel = [this] {
            Shutdown();
            return AssetError {AssetErrorCode::Cancelled, "Plugin startup cancelled"};
        };
        m_Reports.clear();
        std::set<std::string> failed, seen;
        std::string           errors;
        for (const auto& name : resolution.Order)
        {
            const auto& plugin = resolution.Plugins.at(name);
            if (!plugin.Enabled || (!editor && plugin.Manifest.Type == PluginType::Editor))
                continue;
            auto& report = m_Reports[name];
            report.Type = plugin.Manifest.Type;
            if (editor)
            {
                report.Directory = plugin.Directory;
                report.Version = plugin.Manifest.Version;
                report.Modules = plugin.Manifest.Modules;
            }
            const auto  checkpoint = m_Modules.size();
            std::string subject    = "Plugin " + name;
            std::string problem;
            try
            {
                for (const auto& dependency : plugin.Manifest.Dependencies)
                    if (failed.count(dependency.first))
                        throw std::runtime_error("needs unavailable plugin " + dependency.first);
                for (const auto& module : plugin.Manifest.Modules)
                {
                    if (cancelled && cancelled->load())
                        return cancel();
                    subject = "Plugin " + name + "/" + module;
                    if (seen.count(module))
                        throw std::runtime_error("has a duplicate module name");
                    m_Modules.push_back({name + "/" + module,
                                         plugin.Manifest.Type,
                                         {},
                                         {},
                                         {},
                                         m_Components.size(),
                                         m_TimelinePaths.size(),
                                         m_Features.size(),
                                         m_Importers.size(),
                                         m_Panels.size(),
                                         m_Menus.size()});
                    auto entry = FindCompiledModule(plugin, module, modules);
                    if (entry)
                        report.Compiled.push_back(module);
                    else
                    {
                        const auto file = PluginBinaryPath(plugin.Directory, module);
                        if (plugin.Directory.empty() || !std::filesystem::is_regular_file(file))
                            throw std::runtime_error("is missing " + file.filename().u8string());
                        if (plugin.ProjectOwned && !allowProjectBinaries)
                            throw std::runtime_error("does not have permission to run");
                        entry = LoadPluginBinary(file, module, Current().Library, editor ? &report : nullptr);
#ifdef _WIN32
                        PlayerPluginLibraries::Add(Current().Library, name);
#endif
                    }
                    entry(*this);
                    for (const auto& startup : Current().Startup)
                    {
                        if (cancelled && cancelled->load())
                            return cancel();
                        startup();
                    }
                }
            }
            catch (const std::exception& error)
            {
                problem = subject + " " + error.what() + ".";
            }
            catch (...)
            {
                problem = subject + " threw an exception during startup.";
            }
            // The exception itself may have a destructor in the DLL.
            if (problem.empty())
            {
                seen.insert(plugin.Manifest.Modules.begin(), plugin.Manifest.Modules.end());
                if (checkpoint < m_Modules.size())
                {
                    const auto& first = m_Modules[checkpoint];
                    for (size_t i = first.Components; i < m_Components.size(); ++i)
                        report.Components.push_back(m_Components[i]);
                    for (size_t i = first.Features; i < m_Features.size(); ++i)
                        report.Features.push_back(m_Features[i].first);
                    for (size_t i = first.Importers; i < m_Importers.size(); ++i)
                        report.Importers.push_back(m_Importers[i].Name);
                    for (size_t i = first.Panels; i < m_Panels.size(); ++i)
                        report.Panels.push_back(m_Panels[i].Name);
                }
            }
            else
            {
                report.Error = problem;
                Rollback(checkpoint);
                failed.insert(name);
                if (!errors.empty())
                    errors += "\n";
                errors += problem;
            }
        }
        if (cancelled && cancelled->load())
            return cancel();
        if (!errors.empty())
            return AssetError {AssetErrorCode::InvalidData, errors};
        return std::nullopt;
    }

    void PluginHost::Shutdown() noexcept
    {
        Rollback(0);
        m_Reports.clear();
    }

    void PluginHost::Rollback(size_t count) noexcept
    {
        while (m_Modules.size() > count)
        {
            auto& module = m_Modules.back();
            for (auto callback = module.Shutdown.rbegin(); callback != module.Shutdown.rend(); ++callback)
                try
                {
                    (*callback)();
                }
                catch (const std::exception& error)
                {
                    ReportShutdown(module.Name, error.what());
                }
                catch (...)
                {
                    ReportShutdown(module.Name, "unknown exception");
                }
            while (m_Components.size() > module.Components)
            {
                ComponentRegistry::Runtime().Unregister(m_Components.back());
                m_Components.pop_back();
            }
            while (m_TimelinePaths.size() > module.Paths)
            {
                TimelinePaths().erase(m_TimelinePaths.back());
                m_TimelinePaths.pop_back();
            }
            m_Features.resize(module.Features);
            m_Importers.resize(module.Importers);
            m_Panels.resize(module.Panels);
            m_Menus.resize(module.Menus);
            m_Modules.pop_back();
        }
    }
    void PluginHost::RegisterComponent(ComponentEntry entry)
    {
        entry.PluginModule = Current().Name;
        entry.Library      = Current().Library;
        if (!entry.Icon)
            entry.Icon = "+";
        const auto name = entry.Name;
        ComponentRegistry::Runtime().RegisterEntry(std::move(entry));
        m_Components.push_back(name);
    }
    void PluginHost::RegisterRenderFeature(std::string name, std::function<std::unique_ptr<RenderFeature>()> factory)
    {
        // Existing SDK overlays use SpriteBatch and predate explicit requirements.
        RegisterRenderFeature(std::move(name), std::move(factory), {FeatureShader::SpriteBatch});
    }
    void IPluginContext::RegisterRenderFeature(std::string name,
                                               std::function<std::unique_ptr<RenderFeature>()> factory,
                                               std::initializer_list<FeatureShader> requirements)
    {
        auto& host = dynamic_cast<PluginHost&>(*this);
        const auto& module = host.Current().Name;
        if (name.empty() || !factory)
            throw std::runtime_error("Invalid plugin render feature");
        for (const auto& feature : host.m_Features)
            if (feature.first == name)
                throw std::runtime_error("Duplicate plugin render feature " + name);
        host.m_Features.emplace_back(std::move(name), std::move(factory));
        host.m_Reports.at(module.substr(0, module.find('/'))).Shaders.insert(requirements);
    }
    void PluginHost::RegisterAssetImporter(RegisteredImporter importer)
    {
        if (Current().Library && importer.Importer)
        {
            using Owner       = PluginObject<decltype(importer.Importer)>;
            auto owner        = std::make_shared<Owner>(Owner {Current().Library, importer.Importer});
            importer.Importer = decltype(importer.Importer)(owner, owner->Object.get());
        }
        m_Importers.push_back(std::move(importer));
        auto validation = CreateImporters();
        if (const auto* error = std::get_if<AssetError>(&validation))
            throw std::runtime_error(error->Message);
    }
    void IPluginContext::RegisterPipelines(PluginPipelineBuilder build)
    {
        if (!build)
            throw std::invalid_argument("Invalid plugin pipeline builder");
        dynamic_cast<PluginHost&>(*this).Current().Pipelines.emplace_back(std::move(build));
    }

    void PluginHost::InstallPlayerPipelines(RenderFeatureSet& features, const std::atomic<bool>* closed)
    {
        std::unique_ptr<PipelinePreparation> preparation;
        for (auto& module : m_Modules)
        {
            if (module.Pipelines.empty())
                continue;
            if (!preparation)
                preparation = std::make_unique<PipelinePreparation>();
            if (module.Library)
                features.m_Libraries.push_back(module.Library);
            for (auto& build : module.Pipelines)
                preparation->Builders.emplace_back(module.Name, std::move(build));
            module.Pipelines.clear();
        }
        if (preparation)
        {
            preparation->Closed = closed;
            // Unnamed internal entries cannot conflict with public registrations.
            features.m_Entries.push_back({{}, std::move(preparation), true});
        }
    }
    void PluginHost::FinishPlayerPipelines(RenderFeatureSet& features)
    {
        auto& entries = features.m_Entries;
        entries.erase(std::remove_if(entries.begin(), entries.end(), [](const auto& entry) {
            return dynamic_cast<PipelinePreparation*>(entry.Feature.get()) != nullptr;
        }), entries.end());
    }
    void PluginHost::RegisterEditorPanel(PluginEditorPanel panel)
    {
        if (Current().Type != PluginType::Editor)
            throw std::runtime_error("Editor panels require an Editor plugin");
        if (panel.Name.empty() || !panel.Draw)
            throw std::runtime_error("Invalid editor panel");
        panel.Draw = KeepCallback(Current().Library, std::move(panel.Draw));
        m_Panels.push_back(std::move(panel));
    }
    void PluginHost::RegisterMenuItem(PluginMenuItem item)
    {
        if (Current().Type != PluginType::Editor)
            throw std::runtime_error("Editor menu items require an Editor plugin");
        if (item.Name.empty() || !item.Execute)
            throw std::runtime_error("Invalid editor menu item");
        item.Execute = KeepCallback(Current().Library, std::move(item.Execute));
        m_Menus.push_back(std::move(item));
    }
    void PluginHost::RegisterTimelineProperty(std::string path, PluginTimelineProperty property)
    {
        Current();
        if (path.empty() || !property || TimelinePaths().count(path))
            throw std::runtime_error("Invalid or duplicate Timeline property " + path);
        TimelinePaths().emplace(path, std::move(property));
        m_TimelinePaths.push_back(std::move(path));
    }
    void PluginHost::OnStartup(std::function<void()> callback)
    {
        if (callback)
            Current().Startup.push_back(std::move(callback));
    }
    void PluginHost::OnShutdown(std::function<void()> callback)
    {
        if (callback)
            Current().Shutdown.push_back(std::move(callback));
    }
    void PluginHost::InstallRenderFeatures(RenderFeatureSet& features) const
    {
        for (size_t i = 0; i < m_Modules.size(); ++i)
        {
            const auto& module = m_Modules[i];
            const auto  end    = i + 1 == m_Modules.size() ? m_Features.size() : m_Modules[i + 1].Features;
            if (module.Library && end > module.Features)
                features.m_Libraries.push_back(module.Library);
            for (size_t j = module.Features; j < end; ++j)
            {
                const auto& [name, factory] = m_Features[j];
                try
                {
                    features.Register(name, factory());
                }
                catch (const std::exception& error)
                {
                    RenderFeatureSet::ReportPipelineFailure("Plugin " + module.Name + " " + name + ": " + error.what());
                }
                catch (...)
                {
                    RenderFeatureSet::ReportPipelineFailure("Plugin " + module.Name + " could not create " + name);
                }
            }
        }
    }
    std::variant<ImporterRegistry, AssetError> PluginHost::CreateImporters() const
    {
        auto registry = CreateDefaultImporterRegistry();
        if (const auto* error = std::get_if<AssetError>(&registry))
            return *error;
        for (const auto& importer : m_Importers)
        {
            // Registry stores const importers; the registration interface promises no mutation.
            auto result = std::get<ImporterRegistry>(registry).Register(
                importer.Name, importer.Extensions, std::const_pointer_cast<AssetImporterBase>(importer.Importer));
            if (const auto* error = std::get_if<AssetError>(&result))
                return *error;
        }
        return registry;
    }
    bool PluginTimelineHasComponent(Entity entity, const std::string& name)
    {
        for (const auto& component : ComponentRegistry::Runtime().Entries())
            if (component.Name == name)
                return component.Has(entity);
        return false;
    }
    void AppendPluginTimelinePaths(std::vector<std::string>& paths)
    {
        for (const auto& entry : TimelinePaths())
            paths.push_back(entry.first);
    }
    bool ApplyPluginTimelineProperty(Scene& scene, Entity entity, const std::string& path, glm::vec4& value, bool write)
    {
        const auto found = TimelinePaths().find(path);
        return found != TimelinePaths().end() && found->second(scene, entity, value, write);
    }
} // namespace Kans
