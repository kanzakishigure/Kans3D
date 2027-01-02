#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <atomic>
#include <functional>
#include <initializer_list>
#include <set>
#include <memory>
#include "Kans3D/Asset/Importer/ImporterRegistry.h"
#include "Kans3D/Renderer/Features/RenderFeature.h"
#include "Kans3D/Scene/Components/ComponentRegistry.h"
#include "PluginManifest.h"

namespace Kans
{
    struct PluginEditorPanel
    {
        std::string           Name;
        std::function<void()> Draw;
    };
    struct PluginMenuItem
    {
        std::string           Name;
        std::function<void()> Execute;
    };
    using PluginTimelineProperty = std::function<bool(Scene&, Entity, glm::vec4&, bool)>;
    // Declare every optional renderer path the feature can enable, even in an otherwise empty scene.
    enum class FeatureShader
    {
        SpriteBatch, Bloom, DepthOfField, AutomaticExposure, Fog, Reflections, AmbientOcclusion,
        Text, UI, Video, Mesh, Shadows, SpotLight, Subsurface, TemporalAA, ReflectionProbe
    };
    struct PluginPipelines
    {
        std::vector<RenderHardware::PipelineDesc>           Graphics;
        std::vector<RenderHardware::ComputePipelineDesc>    Compute;
        std::vector<RenderHardware::RayTracingPipelineDesc> RayTracing;
    };
    using PluginPipelineBuilder = std::function<void(const RenderView&, RenderFrame&, PluginPipelines&)>;
    class IPluginContext
    {
    public:
        virtual ~IPluginContext()                                                                   = default;
        virtual void RegisterComponent(ComponentEntry entry)                                        = 0;
        virtual void RegisterRenderFeature(std::string                                     name,
                                           std::function<std::unique_ptr<RenderFeature>()> factory) = 0;
        KANS_API void RegisterRenderFeature(std::string name,
                                            std::function<std::unique_ptr<RenderFeature>()> factory,
                                            std::initializer_list<FeatureShader> requirements);
        // Called on the device thread for each startup view before feature preparation in the exported player.
        KANS_API void RegisterPipelines(PluginPipelineBuilder build);
        virtual void RegisterAssetImporter(RegisteredImporter importer)                             = 0;
        virtual void RegisterEditorPanel(PluginEditorPanel panel)                                   = 0;
        virtual void RegisterMenuItem(PluginMenuItem item)                                          = 0;
        virtual void RegisterTimelineProperty(std::string path, PluginTimelineProperty property)    = 0;
        // Register during the explicit module entry; startup executes after registration.
        virtual void OnStartup(std::function<void()> callback)  = 0;
        virtual void OnShutdown(std::function<void()> callback) = 0;
    };
    using PluginModuleEntry = void (*)(IPluginContext&);
    struct PluginModuleRegistration
    {
        std::string           Plugin, Name;
        PluginType            Type;
        PluginModuleEntry     Register = nullptr;
        std::filesystem::path Directory;
        std::string           Version;
    };
    KANS_API std::filesystem::path PluginBinaryPath(const std::filesystem::path& directory, const std::string& module);
    // Generated CMake translation units reference every entry explicitly, retaining static archives.
    KANS_API std::vector<PluginModuleRegistration> CompiledRuntimePluginModules();
    KANS_EDITOR_API std::vector<PluginModuleRegistration> CompiledEditorPluginModules();

    KANS_API PluginModuleEntry FindCompiledModule(const DiscoveredPlugin& plugin, const std::string& module,
                                                   const std::vector<PluginModuleRegistration>& modules);
    struct PluginReport
    {
        std::string Error;
        PluginType Type = PluginType::Runtime;
        std::filesystem::path Directory;
        std::string Version;
        std::vector<std::string> Modules;
        std::map<std::filesystem::path, std::string> Binaries;
        std::set<FeatureShader> Shaders;
        std::vector<std::string> Components, Features, Importers, Panels, Compiled;
    };
    class KANS_TYPE_API PluginHost final : public IPluginContext
    {
    public:
        KANS_API ~PluginHost();
        KANS_API std::optional<AssetError> Start(const PluginResolution&                      resolution,
                                                 const std::vector<PluginModuleRegistration>& modules,
                                                 bool                                         editor,
                                                 const std::atomic<bool>*                     cancelled = nullptr,
                                                 bool allowProjectBinaries                              = false);
        KANS_API void                      Shutdown() noexcept;
        const auto& Reports() const { return m_Reports; }
        bool HasRenderFeatures() const { return !m_Features.empty(); }
        KANS_API void                      InstallRenderFeatures(RenderFeatureSet& features) const;
        KANS_API void InstallPlayerPipelines(RenderFeatureSet& features, const std::atomic<bool>* closed);
        KANS_API void FinishPlayerPipelines(RenderFeatureSet& features);
        KANS_API std::variant<ImporterRegistry, AssetError> CreateImporters() const;
        const std::vector<PluginEditorPanel>&      Panels() const { return m_Panels; }
        const std::vector<PluginMenuItem>&         MenuItems() const { return m_Menus; }
        KANS_API void                                       RegisterComponent(ComponentEntry entry) override;
        using IPluginContext::RegisterRenderFeature;
        KANS_API void RegisterRenderFeature(std::string                                     name,
                                            std::function<std::unique_ptr<RenderFeature>()> factory) override;
        KANS_API void RegisterAssetImporter(RegisteredImporter importer) override;
        KANS_API void RegisterEditorPanel(PluginEditorPanel panel) override;
        KANS_API void RegisterMenuItem(PluginMenuItem item) override;
        KANS_API void RegisterTimelineProperty(std::string path, PluginTimelineProperty property) override;
        KANS_API void OnStartup(std::function<void()> callback) override;
        KANS_API void OnShutdown(std::function<void()> callback) override;

    private:
        friend class IPluginContext;
        struct ModuleState
        {
            std::string                        Name;
            PluginType                         Type;
            std::shared_ptr<void>              Library;
            std::vector<std::function<void()>> Startup, Shutdown;
            size_t                             Components, Paths, Features, Importers, Panels, Menus;
            std::vector<PluginPipelineBuilder> Pipelines;
        };
        std::map<std::string, PluginReport> m_Reports;
        void                     Rollback(size_t count) noexcept;
        std::vector<ModuleState> m_Modules;
        std::vector<std::string> m_Components, m_TimelinePaths;
        std::vector<std::pair<std::string, std::function<std::unique_ptr<RenderFeature>()>>> m_Features;
        std::vector<RegisteredImporter>                                                      m_Importers;
        std::vector<PluginEditorPanel>                                                       m_Panels;
        std::vector<PluginMenuItem>                                                          m_Menus;
        KANS_API ModuleState&                                                                Current();
    };
    void AppendPluginTimelinePaths(std::vector<std::string>& paths);
    bool PluginTimelineHasComponent(Entity entity, const std::string& component);
    bool ApplyPluginTimelineProperty(Scene&, Entity, const std::string&, glm::vec4&, bool);
} // namespace Kans

#ifdef KANS_PLUGIN_DLL
#include "KansBuild.h"
#include "PluginStamp.h"
#define KANS_PLUGIN_MODULE(Name) \
    KANS_PLUGIN_EXPORT const char KansPluginStamp[] = \
        "Kans|" KANS_PLUGIN_VERSION "|" KANS_BUILD_ID "|" KANS_PLUGIN_TOOLSET "|" KANS_PLUGIN_CONFIG \
        "|" KANS_PLUGIN_INTERFACE "|" #Name; \
    KANS_PLUGIN_EXPORT void KansPluginEntry(::Kans::IPluginContext& context)
#else
#define KANS_PLUGIN_MODULE(Name) void KansPluginModule_##Name(::Kans::IPluginContext& context)
#endif
