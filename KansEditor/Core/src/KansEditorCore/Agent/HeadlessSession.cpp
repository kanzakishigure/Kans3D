#include "HeadlessSession.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Plugin/PluginPermission.h"

#include <cstdlib>
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/RHI/Vulkan/VulkanDevice.h"
#include "Kans3D/Renderer/Renderer.h"
#include "KansEditorCore/Launcher/LauncherModel.h"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace RH = RenderHardware;

    HeadlessSession::HeadlessSession(const fs::path& path)
    {
        const auto  selection = Launcher::ResolveSelection(path);
        const auto* file      = std::get_if<fs::path>(&selection);
        if (!file)
            throw std::runtime_error("Cannot open project " + path.u8string());
        m_ProjectFile     = *file;
        const auto loaded = LoadProjectFile(*file);
        if (const auto* error = std::get_if<AssetError>(&loaded))
            throw std::runtime_error(error->Message);
        if (auto error = ProjectVersionProblem(std::get<ProjectFile>(loaded)))
            throw std::runtime_error(error->Message);
        const auto editorRoot =
            KansFileSystem::FindEditorRoot(KansFileSystem::GetExecutableDirectory(), fs::current_path());
        if (!editorRoot)
            throw std::runtime_error("Editor root not found (Resources and KansEditor.ini are required)");
        m_ConfigFile      = *editorRoot / "KansEditor.ini";
        const auto config = MakeProjectConfig(file->parent_path(), std::get<ProjectFile>(loaded));
        try
        {
            KansFileSystem::Init(m_ConfigFile);
            KansFileSystem::SetProject(config);
            ProjectOpenOptions options;
            options.AllowProjectBinaries =
                PluginPermission::AllowedForCommand() || PluginPermission(*file).Read().value_or(false);
            options.Editor        = true;
            options.EditorModules = CompiledEditorPluginModules();
            auto opened           = Project::Open(config, options);
            if (const auto* error = std::get_if<AssetError>(&opened))
                throw std::runtime_error(error->Message);
            const auto& problem = std::get<Scope<Project>>(opened)->PluginStartupError();
            if (!problem.empty() && Log::GetCoreLogger())
                CORE_WARN("{}", problem);
            m_Imports.reset(new EditorAssetImportService(std::move(std::get<Scope<Project>>(opened))));
        }
        catch (...)
        {
            KansFileSystem::ShutDown();
            throw;
        }
    }

    HeadlessSession::~HeadlessSession()
    {
        if (m_Device)
        {
            try
            {
                Renderer::Shutdown();
            }
            catch (const std::exception& error)
            {
                CORE_ERROR("Headless device shutdown: {}", error.what());
            }
        }
        m_Device.reset();
        m_Imports.reset();
        KansFileSystem::ShutDown();
    }

    Project& HeadlessSession::GetProject() const { return *m_Imports->m_Project; }

    fs::path HeadlessSession::ResolveScene(const fs::path& path) const
    {
        return (GetProject().GetConfig().RootDirectory / path).lexically_normal();
    }

    const std::shared_ptr<RH::Device>& HeadlessSession::Device(uint32_t framesInFlight)
    {
        if (!m_Device)
        {
            RH::VulkanDeviceOptions options;
            const char*             requireCpu = std::getenv("KANS_VULKAN_REQUIRE_CPU");
            options.RequireCpuDevice           = requireCpu && std::string_view(requireCpu) == "1";
            options.AsynchronousHeadlessFrames = true;
            RH::DeviceDesc desc;
            desc.FramesInFlight = framesInFlight;
            const auto backend  = RH::ResolveStartupBackend(m_ConfigFile.u8string());
            RH::InitializeHeadlessDevice(backend, RH::CreateVulkanDevice(desc, options));
            m_Device = RH::GetSharedDevice();
        }
        return m_Device;
    }
} // namespace Kans
