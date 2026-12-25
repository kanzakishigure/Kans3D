#include "KansEditorCore/AssetChoiceNames.h"
#include "CaptureControls.h"
#include "Components/ComponentEditors.h"
#include "UI/PropertyGrid.h"
#include <fstream>
#include <imgui.h>
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <utility>
#include <set>
#include "Kans3D/Asset/Importer/MaterialSource.h"
#include "Kans3D/Asset/Storage/AssetProvider.h"
#include "Kans3D/Audio/AudioSystem.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/ProjectThumbnail.h"
#include "Kans3D/Project/RecentProjects.h"
#include "Kans3D/Scene/SceneSerializer.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Components/ComponentEditors.h"
#include "Components/ReflectionProbeBake.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include "EditorLayer.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "KansEditorCore/Audio/AudioAttenuationEditing.h"
#include "KansEditorCore/Audio/AudioEditing.h"
#include "KansEditorCore/Audio/AudioEventEditing.h"
#include "KansEditorCore/Audio/MusicSetEditing.h"
#include "KansEditorCore/Components/MaterialAssignment.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "UI/EditorIcons.h"

namespace Kans
{
    namespace
    {
        // "<stem><ext>", or "<stem>2<ext>", ... when taken.
        std::filesystem::path
        UniqueFile(const std::filesystem::path& directory, const std::string& stem, const char* extension)
        {
            auto file = directory / (stem + extension);
            for (int i = 2; std::filesystem::exists(file); ++i)
                file = directory / (stem + std::to_string(i) + extension);
            return file;
        }
    } // namespace

    std::optional<std::string> EditorLayer::OpenProject()
    {
        // Failures stop the startup: the splash shows them with a way back to the Hub.
        auto loaded = LoadProjectFile(m_ProjectFile);
        if (const auto* error = std::get_if<AssetError>(&loaded))
        {
            CORE_ERROR("Cannot load project: {}", error->Message);
            return "Cannot load the project: " + error->Message;
        }
        const auto& file = std::get<ProjectFile>(loaded);
        const auto config = MakeProjectConfig(m_ProjectFile.parent_path(), file);
        m_ProjectConfig   = config;
        m_StartupScene = file.StartupScene;
        std::error_code ec;
        std::filesystem::current_path(config.RootDirectory, ec);
        if (ec)
        {
            CORE_ERROR("Cannot enter project '{}': {}", config.RootDirectory.string(), ec.message());
            return "Cannot enter the project folder " + config.RootDirectory.u8string() + ": " + ec.message();
        }
        KansFileSystem::SetProject(config);
        m_ProjectName = file.Name;
        m_LayoutFile  = Launcher::LayoutFile(config.RootDirectory, config.CacheDirectory);
        Application::Get().GetWindow().SetTitle(file.Name + " - Kans3D Editor");
        if (!OffscreenSession::Current)
        {
            RecentProjects recent(RecentProjects::DefaultStorageFile());
            if (auto error = recent.Load())
                CORE_WARN("Recent projects: {}", error->Message);
            recent.Touch(m_ProjectFile, file.Name, static_cast<int64_t>(std::time(nullptr)));
            if (auto error = recent.Save())
                CORE_WARN("Cannot save recent projects: {}", error->Message);
        }
        ProjectOpenOptions pluginOptions;
        pluginOptions.Editor        = true;
        pluginOptions.EditorModules = CompiledEditorPluginModules();
        auto opened                 = Project::Open(config, pluginOptions);
        if (const auto* error = std::get_if<AssetError>(&opened))
        {
            CORE_ERROR("Cannot open project: {}", error->Message);
            return "Cannot open the project: " + error->Message;
        }
        auto project = std::move(std::get<std::unique_ptr<Project>>(opened));
        // A fresh checkout can have the source and its kmeta before the first Product build.
        const auto layout = config.AudioBusLayout;
        if (layout.IsValid() && !project->GetRuntimeAssetRegistry()->Find(layout, EditorAssetTarget))
        {
            const auto source = project->GetSourceAssetDatabase().FindByID(layout.GetSourceID());
            if (source.Exists && source.Path.GetPath().extension() == ".audiobus")
            {
                AssetBuildOptions options;
                options.Target = EditorAssetTarget;
                auto built     = project->BuildAsset(source.sourceAssetID, options);
                if (const auto* error = std::get_if<AssetError>(&built))
                    CORE_ERROR("Cannot import the project's audio bus layout: {}", error->Message);
            }
        }
        for (const auto& warning : project->GetAssetWarnings())
            CORE_WARN("Project asset cache: {}", warning.Message);
        for (const auto& panel : project->GetPluginHost().Panels())
        {
            PanelSpec pluginPanel;
            pluginPanel.ID          = "Plugin/" + panel.Name;
            pluginPanel.Title       = panel.Name;
            pluginPanel.Icon        = ICON_FA_CUBES;
            pluginPanel.Category    = PanelCategory::Assets;
            pluginPanel.Dock        = PanelDock::Floating;
            pluginPanel.DefaultOpen = false;
            m_Panels.Register(pluginPanel, panel.Draw);
        }
        auto controller = EditorAssetImportService::Create(std::move(project));
        if (const auto* error = std::get_if<AssetError>(&controller))
        {
            CORE_ERROR("Cannot create project import controller: {}", error->Message);
            return std::nullopt;
        }
        m_AssetImports = std::get<Scope<EditorAssetImportService>>(std::move(controller));
        m_ProductImportPanel.Bind(m_AssetImports.get());
        m_MaterialEditor.Bind(m_AssetImports.get());
        m_TimelinePanel.Bind(m_AssetImports.get());
        m_PhysicsMaterialPanel.Bind(m_AssetImports.get());
        m_AudioMixerPanel.Bind(AudioSystem::Get(), m_AssetImports.get(), m_ProjectFile);
        m_AudioProfilerPanel.Bind(AudioSystem::Get());
        m_AudioMixerPanel.SetProjectLayout(config.AudioBusLayout);
        // The panel already plays the layout; the hot reload follows the new reference from now on.
        m_AudioMixerPanel.SetProjectLayoutCallback([this](AssetID layout) { m_ProjectConfig.AudioBusLayout = layout; });
        m_RenderTexturePanel.Bind(m_AssetImports.get());
        m_MaterialParameterCollectionPanel.Bind(m_AssetImports.get());
        m_ProjectSettingsPanel.Bind(m_ProjectFile);
        m_ProjectSettingsPanel.SetAudio(AudioSystem::Get(), m_Assets.get());
        // The Audio page applies to the engine itself; the config follows so hot reloads keep its choices.
        m_ProjectSettingsPanel.SetAudioChangedCallback([this](const AudioSpatialEditing::ProjectAudioValues& audio) {
            m_ProjectConfig.AudioHRTF                = audio.HRTF;
            m_ProjectConfig.DefaultAudioSpatializer  = audio.DefaultSpatializer;
            m_ProjectConfig.DefaultAudioOcclusion    = audio.DefaultOcclusion;
            m_ProjectConfig.MaxOcclusionRaysPerFrame = audio.MaxOcclusionRaysPerFrame;
            m_ProjectConfig.OcclusionStaleFrames     = audio.OcclusionStaleFrames;
        });
        m_PluginsPanel.Bind(m_ProjectFile);
        m_UIDesigner.Bind(m_AssetImports.get());
        ComponentEditors::SetMotionPresetDirectories(SecondaryMotionEditing::BuiltInPresetDirectory(),
                                                     SecondaryMotionEditing::ProjectPresetDirectory(config.RootDirectory));
        BindScriptActions();
        m_ContentBrowserPanel.SetOpenFileCallback([this](const std::filesystem::path& path) {
            if (path.extension() == ".cs") return OpenScript(path);
            if (path.extension() == ".kans")
                ConfirmDiscard("opening " + path.filename().u8string(), [this, path] { Record(OpenScene(path)); });
            else if (path.extension() == ".timeline" && m_TimelinePanel.OpenPreset(path))
                m_Panels.Open(PanelID::Timeline);
            else if (path.extension() == ".material")
                OpenMaterial(path);
            else if (path.extension() == ".matparams")
            {
                m_MaterialParameterCollectionPanel.Open(path);
                m_Panels.Open(PanelID::MaterialParameterCollections);
            }
            else if (path.extension() == ".rendertexture")
            {
                if (m_RenderTexturePanel.IsDirty())
                    m_RenderTexturePanel.Save();
                if (m_RenderTexturePanel.Open(path))
                    m_Panels.Open(PanelID::RenderTexture);
            }
            else if (path.extension() == ".physmat")
                OpenPhysicsMaterial(path);
            else if (path.extension() == ".audiobus")
            {
                if (m_AudioMixerPanel.Open(path))
                    m_Panels.Open(PanelID::AudioMixer);
            }
            else if (path.extension() == ".animcontroller")
                m_Controllers.Open(path);
            else if (path.extension() == ".audioevent")
            {
                // A tab even for a file that cannot be read: it says why where the user opened it.
                m_AudioEvents.Open(path);
                if (!m_AudioEvents.LastError().empty())
                    Record(AssetError {AssetErrorCode::InvalidData, m_AudioEvents.LastError()});
            }
            else if (path.extension() == ".musicset")
            {
                if (m_MusicSetPanel.Open(path))
                    m_Panels.Open(PanelID::MusicSet);
                else
                    Record(AssetError {AssetErrorCode::InvalidData, m_MusicSetPanel.GetStatus()});
            }
            else if (path.extension() == ".retarget")
                OpenRetarget(path);
            else if (path.extension() == ".volume")
                OpenVolumeProfile(path);
            else if (path.extension() == ".audioattenuation")
            {
                if (m_AudioAttenuationPanel.Open(path))
                    m_Panels.Open(PanelID::AudioAttenuation);
                else
                    Record(AssetError {AssetErrorCode::InvalidData, m_AudioAttenuationPanel.GetStatus()});
            }
            else if (path.extension() == ".action")
            {
                if (m_ActionMarkersPanel.Open(path))
                    m_Panels.Open(PanelID::ActionMarkers);
                else
                    Record(AssetError {AssetErrorCode::InvalidData, m_ActionMarkersPanel.GetStatus()});
            }
            else if (path.extension() == ".vfxmodule")
                OpenVfxModule(path);
            else if (path.extension() == ".vfxsystem" || path.extension() == ".vfxemitter")
                OpenVfxSystem(path);
            else if (path.extension() == ".cloth")
                OpenClothFile(path);
            else if (path.extension() == ".ragdoll")
                OpenRagdollFile(path, m_HierarchyPanel.GetSelected());
            else if (path.extension() == ".kui")
                OpenUIAsset(path);
            else
                OpenImporter(path);
        });
        // Its Refresh rescans the sources, then refreshes the published products.
        m_ContentBrowserPanel.SetMovedCallback([this](const auto& from, const auto& to) { FileMoved(from, to); });
        m_ContentBrowserPanel.SetRefreshProductsCallback([this] { Record(RefreshProductAssets()); });
        m_ContentBrowserPanel.SetCreateMaterialCallback(
            [this](const std::filesystem::path& directory) { CreateMaterial(directory); });
        m_ContentBrowserPanel.SetCreateUICallback([this](const std::filesystem::path& directory) {
            // A new screen at 1920 x 1080, scaling with the screen, opened in the designer.
            UIData data;
            data.ScaleMode  = UIScaleMode::ScaleWithScreenSize;
            const auto file = UniqueFile(directory, "NewUI", ".kui");
            if (auto text = SerializeUISource(data); std::holds_alternative<std::string>(text))
            {
                std::ofstream(file, std::ios::binary) << std::get<std::string>(text);
                if (OpenUIAsset(file))
                    if (UIDesignerPanel* document = m_UIDesigner.Find(file))
                        document->Save(); // Builds it, so the project lists it.
            }
        });
        m_ContentBrowserPanel.SetCreateTimelineCallback([this](const std::filesystem::path& directory) {
            TimelineData data;
            data.Length = 5;
            YAML::Emitter out;
            out << EncodeTimelineNode(data);
            std::ofstream(UniqueFile(directory, "NewTimeline", ".timeline"), std::ios::binary) << out.c_str() << '\n';
        });
        m_ContentBrowserPanel.SetCreateControllerCallback([this](const std::filesystem::path& directory) {
            auto created = m_Controllers.Create(directory);
            if (auto error = std::get_if<AssetError>(&created))
                Record(*error);
        });
        m_ContentBrowserPanel.SetCreateAudioEventCallback([this](const std::filesystem::path& directory) {
            m_AudioEvents.OpenNew(directory); // A "New Audio Event" tab; its first Save writes the file.
        });
        m_ContentBrowserPanel.SetCreateRetargetCallback([this](const auto& directory) {
            auto path = directory / "New retarget profile.retarget";
            for (int i = 2; std::filesystem::exists(path); ++i)
                path = directory / ("New retarget profile " + std::to_string(i) + ".retarget");
            std::ofstream file(path);
            file << SerializeRetargetProfile({});
            file.close();
            if (file)
            {
                OpenRetarget(path);
                m_Retarget.Status = BuildSavedSource(m_AssetImports.get(), path);
                m_ContentBrowserPanel.Reveal(path);
            }
        });
        m_ContentBrowserPanel.SetCreateVolumeProfileCallback(
            [this](const auto& directory) { CreateVolumeProfile(directory); });
        m_PropertiesPanel.EditVolumeProfile = [this](AssetID& id) {
            bool created = ComponentEditors::DrawVolumeProfilePicker(id,
                [&] { m_PropertiesPanel.AssetCombo("Profile", AssetType::VolumeProfile, id); },
                [&] { return CreateVolumeProfile(m_ContentBrowserPanel.GetCurrentFolder(), true); });
            if (!id.IsValid() || !PropertyGrid::Row(""))
                return;
            const auto path = created ? m_VolumePath : m_PropertiesPanel.AssetSource(id);
            ImGui::BeginDisabled(path.empty());
            if (ImGui::SmallButton("Edit"))
                OpenVolumeProfile(path);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (created)
                ImGui::SetNextItemOpen(true);
            if (!path.empty() && CaptureControls::Tree("Edit inline"))
            {
                if (path != m_VolumePath)
                    OpenVolumeProfile(path, true);
                if (path == m_VolumePath)
                    DrawVolumeProfile(true);
                ImGui::TreePop();
            }
        };
        m_ContentBrowserPanel.SetCreateAudioAttenuationCallback(
            [this](const std::filesystem::path& directory) { CreateAudioAttenuation(directory); });
        m_ContentBrowserPanel.SetCreateMusicSetCallback(
            [this](const std::filesystem::path& directory) { CreateMusicSet(directory); });
        m_ContentBrowserPanel.SetCreateMusicSetFromClipsCallback(
            [this](const std::vector<std::filesystem::path>& files) {
                if (!files.empty())
                    CreateMusicSet(files.front().parent_path(), files);
            });
        m_ContentBrowserPanel.SetCreateAudioEventFromClipsCallback(
            [this](const std::vector<std::filesystem::path>& files) { CreateAudioEventFromClips(files); });
        m_ContentBrowserPanel.SetCreateMaterialParameterCollectionCallback(
            [this](const std::filesystem::path& directory) {
                const auto file = UniqueFile(directory, "NewMaterialParameters", ".matparams");
                auto       text = SerializeMaterialParameterCollection({file.stem().u8string(), {}});
                if (const auto* error = std::get_if<AssetError>(&text))
                    return Record(*error);
                std::ofstream output(file, std::ios::binary);
                output << std::get<std::string>(text) << '\n';
                output.close();
                if (!output)
                    return Record(AssetError {AssetErrorCode::IoError, "Cannot create material parameter collection"});
                if (m_MaterialParameterCollectionPanel.Open(file))
                    m_MaterialParameterCollectionPanel.Save();
                m_Panels.Open(PanelID::MaterialParameterCollections);
            });
        m_ContentBrowserPanel.SetCreateRenderTextureCallback([this](const std::filesystem::path& directory) {
            auto created = VideoEditing::CreateRenderTextureFile(directory, "NewRenderTexture", {});
            if (const auto* e = std::get_if<AssetError>(&created))
                return Record(*e);
            const auto file = std::get<std::filesystem::path>(created);
            if (m_RenderTexturePanel.Open(file))
            {
                m_RenderTexturePanel.Save();
                m_Panels.Open(PanelID::RenderTexture);
            }
        });
        m_ContentBrowserPanel.SetCreatePhysicsMaterialCallback([this](const std::filesystem::path& directory) {
            auto created = PhysicsEditing::CreatePhysicsMaterialFile(directory);
            if (const auto* error = std::get_if<AssetError>(&created))
                return Record(*error);
            // Import it (so colliders can pick it) and open it for editing.
            OpenPhysicsMaterial(std::get<std::filesystem::path>(created));
            m_PhysicsMaterialPanel.Save();
        });
        m_ContentBrowserPanel.SetCreateVfxModuleCallback(
            [this](const std::filesystem::path& directory) { m_VfxModuleCreate.Open(directory); });
        m_ContentBrowserPanel.SetCreateVfxSystemCallback(
            [this](const std::filesystem::path& directory) { m_VfxSystemCreate.OpenSystem(directory); });
        // The same source dispatch as the browser, including mounted files and VFX emitters.
        const auto start = [this](AssetEditorWindow& editor, std::string extension, std::function<void()> create) {
            AssetEditorWindow::StartActions actions;
            actions.DrawPreview = [this](const Browser::Entry& entry, ImVec2 at, ImVec2 end) {
                return m_ContentBrowserPanel.DrawFilePreview(entry, at, end);
            };
            actions.Create = std::move(create);
            actions.Open = [this](const auto& path) { m_ContentBrowserPanel.OpenSource(path); };
            actions.Browse = [this, extension] {
                std::vector<std::filesystem::path> files;
                auto sources = m_AssetImports->GetSources();
                if (auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
                    for (const auto& source : *list)
                    {
                        const auto ext = source.Path.GetPath().extension();
                        if (source.Exists && (ext == extension || (extension == ".vfxsystem" && ext == ".vfxemitter")))
                            files.push_back(m_AssetImports->ResolveSourcePath(source.Path));
                    }
                std::sort(files.begin(), files.end());
                return files;
            };
            if (extension == ".ragdoll")
            {
                actions.Models = [this] {
                    std::vector<std::filesystem::path> files;
                    for (const auto& product : ProjectVfxAssets(AssetType::Skeleton))
                        if (std::find(files.begin(), files.end(), product.second) == files.end())
                            files.push_back(product.second);
                    return files;
                };
                actions.CreateFromModel = [this](const auto& path) { CreateRagdollForModel(path); };
            }
            editor.SetStartActions(std::move(actions));
        };
        start(m_MaterialEditor.Window(), ".material", [this] { CreateMaterial(m_ContentBrowserPanel.GetCurrentFolder()); });
        start(m_UIDesigner.Window(), ".kui", [this] { m_ContentBrowserPanel.CreateUI(); });
        start(m_VfxModules.Window(), ".vfxmodule", [this] { m_VfxModuleCreate.Open(m_ContentBrowserPanel.GetCurrentFolder()); });
        start(m_VfxSystems.Window(), ".vfxsystem", [this] { m_VfxSystemCreate.OpenSystem(m_ContentBrowserPanel.GetCurrentFolder()); });
        start(m_Controllers.Window(), ".animcontroller", [this] {
            auto created = m_Controllers.Create(m_ContentBrowserPanel.GetCurrentFolder());
            if (auto error = std::get_if<AssetError>(&created))
                Record(*error);
        });
        start(m_Ragdolls.Window(), ".ragdoll", {});
        start(m_AudioEvents.Window(), ".audioevent", [this] { m_AudioEvents.OpenNew(m_ContentBrowserPanel.GetCurrentFolder()); });
        m_ContentBrowserPanel.SetCreateVfxEmitterCallback([this](const std::filesystem::path& directory) {
            m_VfxSystemCreate.OpenEmitter(directory, [this] { return ProjectVfxAssets(AssetType::VfxEmitter); });
        });
        m_ContentBrowserPanel.SetImportCallback(
            [this](const std::vector<std::filesystem::path>& files) { m_SceneAssetImports.Request(files); });
        AssetChoiceImport::Get().Import  = [this](const auto& file) { m_SceneAssetImports.Request({file}); };
        AssetChoiceImport::Get().StateOf = [this](const auto& file) {
            return m_AssetImports ? m_SceneAssetImports.StateOf(*m_AssetImports, file) : AssetChoiceImport::State {};
        };
        m_SceneAssetImports.Intercept = [this](const SourceAssetMetadata& source) {
            // A point cache needs its mesh first.
            const auto mesh = source.Import.Settings.find("pc2.mesh");
            if (source.Import.Importer != "PointCacheImporter" ||
                (mesh != source.Import.Settings.end() && !mesh->second.empty()))
                return false;
            OpenImporter(m_AssetImports->ResolveSourcePath(source.Path));
            return true;
        };
        m_ContentBrowserPanel.SetImportSettingsCallback(
            [this](const std::filesystem::path& path) { OpenImporter(path); });
        m_ContentBrowserPanel.SetExtractMaterialsCallback(
            [this](const std::filesystem::path& path) { ExtractMaterials(path); });
        m_ContentBrowserPanel.SetCreateInstanceCallback(
            [this](const std::filesystem::path& path) { CreateMaterialInstance(path); });
        m_PropertiesPanel.SetMaterialActions(
            {[this](const std::filesystem::path& file) { OpenMaterial(file); },
             [this](const std::filesystem::path& file) { m_ContentBrowserPanel.Reveal(file); },
             [this](AssetID parent, const std::filesystem::path& source, const SlotParts& parts) {
                 CreateSlotInstance(parent, source, parts);
             }});
        m_ContentBrowserPanel.SetErrorCallback(
            [this](const std::string& message) { Record(AssetError {AssetErrorCode::InvalidArgument, message}); });
        m_ContentBrowserPanel.Bind(m_AssetImports.get());
        m_Controllers.ActiveScene = [this] { return m_ActiveScene.get(); };
        m_Controllers.Selection = [this] { return m_HierarchyPanel.GetSelected(); };
        m_Controllers.Published = [this](const std::filesystem::path& file) {
            return m_Controllers.FindController(file);
        };
        m_PropertiesPanel.SetControllerActions(
            [this](AssetID id) {
                const auto file = SourceFileOf(id);
                if (!file.empty())
                    m_Controllers.Open(file);
                else
                    Record(AssetError {AssetErrorCode::NotFound, "The controller has no source file"});
            },
            [this](Entity character) {
                if (!m_ActiveScene || m_Play.IsActive())
                    return;
                auto directory = m_ScenePath.empty() ? m_ContentBrowserPanel.GetCurrentFolder() : m_ScenePath.parent_path();
                if (directory.empty() && m_AssetImports)
                    directory = m_AssetImports->GetConfig().AssetDirectory;
                auto created = m_Controllers.Create(directory, m_ActiveScene, character);
                if (auto error = std::get_if<AssetError>(&created))
                    Record(*error);
            });
        m_ProductImportPanel.SetPlaceCallback([this](const std::filesystem::path& file) { PlaceAsset(file); });
        m_ProductImportPanel.SetOpenMaterialCallback([this](const std::filesystem::path& file) { OpenMaterial(file); });
        m_HierarchyPanel.SetFileDropCallback([this](const std::filesystem::path& file, Entity parent) {
            if (file.extension() == ".cs")
                DropScript(file, parent);
            else
                DropAssets(file, parent);
        });
        CORE_INFO("Opened project '{}'", m_AssetImports->GetConfig().Name);
        // Re-import products built by older importers (up-to-date sources are only
        // checked). Models appear once the sweep's registry is applied in Poll.
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        Record(m_AssetImports->StartOutdated(options));
        m_SceneAssetImports.CollectProject(*m_AssetImports);
        return std::nullopt;
    }

    std::variant<std::monostate, AssetError> EditorLayer::RefreshProductAssets(Ref<const AssetRegistry> snapshot)
    {
        KANS_PROFILE_SCOPE("Refresh editor product assets");
        if (!m_AssetImports || !m_Viewport)
            return AssetError {AssetErrorCode::NotFound, "Project/scene renderer is unavailable"};
        if (!snapshot)
            snapshot = m_AssetImports->GetRuntimeAssetRegistry();
        auto& pickers = AssetChoiceImport::Get();
        auto  choices = BuildAssetChoices(*m_AssetImports, *snapshot, &pickers.Files);
        pickers.Missing.clear();
        for (const auto& choice : choices)
            if (!choice.Imported)
                pickers.Missing.emplace(choice.ID, choice.SourcePath);
        m_ContentBrowserPanel.SetProductNames(choices);
        m_MaterialEditor.SetAssetChoices(choices);
        m_RenderTexturePanel.SetAssetChoices(choices);
        m_Controllers.Choices = choices;
        m_TimelinePanel.SetAssetChoices(choices);
        m_UIDesigner.SetAssetChoices(choices);
        m_Ragdolls.SetAssetChoices(choices);
        m_AudioEvents.SetAssetChoices(choices);
        m_MusicSetPanel.SetAssetChoices(choices);
        m_ActionMarkersPanel.SetAssetChoices(choices);
        m_AudioProfilerPanel.SetAssetChoices(choices);
        m_ProjectSettingsPanel.SetAssetChoices(choices);
        m_AudioEventNames.clear();
        for (const auto& choice : choices)
            if (choice.Type == AssetType::AudioEvent)
                m_AudioEventNames[choice.ID] = std::filesystem::u8path(choice.Name).stem().u8string();
        m_PropertiesPanel.SetAssetChoices(std::move(choices));
        for (auto* system : m_VfxSystems.Documents())
        {
            system->SetEmitterResolver(ProjectEmitterResolver());
            system->RefreshModules();
        }
        m_PropertiesPanel.InvalidateEnvironmentMaps();
        if (m_Assets)
        {
            auto changed = m_Assets->SetRegistry(std::move(snapshot));
            if (const auto* error = std::get_if<AssetError>(&changed))
                return *error;
            m_MaterialThumbnails->Publish(*m_Assets->GetRegistry(), m_PropertiesPanel.AssetChoices(), EditorAssetTarget);
            AudioSystem::ReloadProjectBusLayout(m_ProjectConfig, *m_Assets, std::get<ProductChangeSet>(changed));
            const auto& products = std::get<ProductChangeSet>(changed);
            if (m_ActiveScene && !m_Play.IsActive() && (!products.Added.empty() || !products.Modified.empty()))
                m_ActiveScene->BeginLoad({}, false);
            return std::monostate {};
        }
        auto provider = LooseFileAssetProvider::Open(m_AssetImports->GetProductDirectory());
        if (const auto* error = std::get_if<AssetError>(&provider))
            return *error;
        AssetManagerSpecification spec;
        spec.Target = EditorAssetTarget;
        if (!OffscreenSession::Current && AsyncSceneOpenEnabled())
            spec.WorkerCount = 4;
        m_Assets    = CreateScope<AssetManager>(
            std::get<Ref<LooseFileAssetProvider>>(std::move(provider)), std::move(snapshot), std::move(spec));
        AudioSystem::LoadProjectBusLayout(m_ProjectConfig, *m_Assets);
        m_Viewport->SetAssetManager(m_Assets.get());
        m_ViewportPanel.SetAssetManager(m_Assets.get());
        m_RenderTexturePanel.SetResources(m_Viewport->GetAssetCache());
        m_MaterialPreview->SetResources(m_Viewport->GetAssetCache(), m_Viewport->GetEnvironment());
        m_UIDesigner.SetRenderer(m_Viewport->GetRenderer(), m_Viewport->GetAssetCache());
        // The designer resolves nested UI and fonts as the game does.
        m_UIDesigner.SetResolvers(
            [assets = m_Assets.get()](AssetID id) -> Ref<const UIAsset> {
                auto s = assets->Request<UIAsset>(id);
                return s.IsReady() ? s.Asset : Ref<const UIAsset>();
            },
            [assets = m_Assets.get()](AssetID id) -> Ref<const FontAsset> {
                auto s = assets->Request<FontAsset>(id);
                return s.IsReady() ? s.Asset : Ref<const FontAsset>();
            });
        m_MaterialThumbnails->Publish(*m_Assets->GetRegistry(), m_PropertiesPanel.AssetChoices(), EditorAssetTarget);
        m_ThumbnailRenderer->SetResources(m_Viewport->GetAssetCache(), m_Viewport->GetEnvironment());
        m_PropertiesPanel.SetAssetManager(m_Assets.get());
        m_ProjectSettingsPanel.SetAudio(AudioSystem::Get(), m_Assets.get());
        m_PropertiesPanel.SetRenderAssets(m_Viewport->GetAssetCache());
        m_MaterialEditor.SetAssetManager(m_Assets.get());
        m_Ragdolls.SetAssetManager(m_Assets.get());
        m_TimelinePanel.SetAssetManager(m_Assets.get());
        m_MaterialEditor.SetUsageQuery([this](AssetID material) {
            return m_ActiveScene ? FindMaterialUses(*m_ActiveScene, material, m_Assets.get()) :
                                   std::vector<MaterialUse> {};
        });
        m_MaterialEditor.SetSelectCallback([this](UUID entity) {
            if (m_ActiveScene)
                m_HierarchyPanel.SetSelected(m_ActiveScene->GetEntityByUUID(entity));
            m_MajorTabs.ActivateScene(); // The selection shows in the scene.
        });
        return std::monostate {};
    }

    std::vector<EditorAssetChoice> EditorLayer::CollectAssetChoices(const AssetRegistry& registry) const
    {
        KANS_PROFILE_SCOPE("Collect editor asset choices");
        return BuildAssetChoices(*m_AssetImports, registry);
    }

    std::string EditorLayer::AudioEventName(AssetID event) const
    {
        const auto found = m_AudioEventNames.find(event);
        return found == m_AudioEventNames.end() ? std::string() : found->second;
    }

    void EditorLayer::CreateAudioEventFromClips(const std::vector<std::filesystem::path>& files)
    {
        if (!m_AssetImports || files.empty())
            return;
        // Each file's published AudioClip, in the order selected.
        const auto registry = m_AssetImports->GetRuntimeAssetRegistry();
        if (!registry)
            return;
        const auto           choices = CollectAssetChoices(*registry);
        std::vector<AssetID> clips;
        for (const auto& file : files)
        {
            std::error_code error;
            const auto      path = std::filesystem::weakly_canonical(file, error);
            for (const auto& choice : choices)
                if (choice.Type == AssetType::AudioClip && choice.SourcePath == path)
                {
                    AssetChoiceImport::Get().Use(choice);
                    clips.push_back(choice.ID);
                    break;
                }
        }
        if (clips.empty())
            return Record(
                AssetError {AssetErrorCode::NotFound, "These audio files are not in the project"});
        // A name no file and no open document uses (a deleted file's tab may still be open).
        auto created = m_AudioEvents.CreateEvent(
            files.front().parent_path(), files.front().stem().u8string(), AudioEventEditing::FromClips(clips));
        if (const auto* error = std::get_if<AssetError>(&created))
            return Record(*error);
        const auto file = std::get<std::filesystem::path>(created);
        BuildSavedSource(m_AssetImports.get(), file);
        m_AudioEvents.Open(file);
        if (!m_AudioEvents.LastError().empty())
            Record(AssetError {AssetErrorCode::InvalidData, m_AudioEvents.LastError()});
        m_ContentBrowserPanel.Reveal(file);
    }

    void EditorLayer::FileMoved(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        for (auto* window : AssetEditors())
            window->FileMoved(from, to);
        const auto follow = [&](auto& panel) {
            if (const auto file = Browser::FollowMove(panel.GetFile(), from, to))
                panel.SetFile(*file);
        };
        follow(m_ActionMarkersPanel);
        follow(m_AudioAttenuationPanel);
        follow(m_AudioMixerPanel);
        follow(m_MaterialParameterCollectionPanel);
        follow(m_MusicSetPanel);
        follow(m_PhysicsMaterialPanel);
        follow(m_RenderTexturePanel);
        m_TimelinePanel.FileMoved(from, to);
        for (auto* path : {&m_Retarget.Path, &m_VolumePath, &m_ScenePath})
            if (const auto file = Browser::FollowMove(*path, from, to))
                *path = *file;
    }

    void EditorLayer::OpenRetarget(const std::filesystem::path& path)
    {
        std::ifstream file(path);
        auto          data = ParseRetargetProfile(std::string(std::istreambuf_iterator<char>(file), {}));
        if (auto* error = std::get_if<AssetError>(&data))
            return Record(*error);
        m_Retarget         = {};
        m_Retarget.Path    = path;
        m_Retarget.Profile = std::get<RetargetProfileData>(std::move(data));
        m_Panels.Open(PanelID::Retarget);
    }
    void EditorLayer::DrawRetarget()
    {
        if (m_Retarget.Path.empty())
            return;
        auto entity   = m_HierarchyPanel.GetSelected();
        auto contacts = entity && entity.HasComponent<AnimatorComponent>() ?
                            &entity.GetComponent<AnimatorComponent>().Retargets :
                            nullptr;
        m_Retarget.Draw(
            m_PropertiesPanel,
            [this](const auto& path) {
                m_Retarget.Status = BuildSavedSource(m_AssetImports.get(), path);
                m_ContentBrowserPanel.Reveal(path);
            },
            contacts);
    }
    void EditorLayer::OpenVolumeProfile(const std::filesystem::path& file, bool inlineEdit)
    {
        std::ifstream input(file);
        auto result = ParseVolumeProfile(std::string(std::istreambuf_iterator<char>(input), {}));
        if (auto* error = std::get_if<AssetError>(&result))
            return Record(*error);
        m_VolumeProfile = std::get<VolumeProfileData>(std::move(result));
        m_VolumePath = file;
        m_VolumeStatus.clear();
        if (!inlineEdit)
            m_Panels.Open(PanelID::VolumeProfile);
    }

    AssetID EditorLayer::CreateVolumeProfile(const std::filesystem::path& directory, bool inlineEdit)
    {
        if (!m_AssetImports)
            return {};
        auto file = ComponentEditors::NewVolumeProfileFile(directory);
        if (file.empty())
            return {};
        OpenVolumeProfile(file, inlineEdit);
        m_VolumeStatus = BuildSavedSource(m_AssetImports.get(), file);
        m_ContentBrowserPanel.Reveal(file);
        auto sources = m_AssetImports->GetSources();
        if (auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& source : *list)
                if (source.Exists && std::filesystem::weakly_canonical(m_AssetImports->ResolveSourcePath(source.Path)) ==
                                         std::filesystem::weakly_canonical(file))
                    return AssetID(source.sourceAssetID, 1);
        return {};
    }

    void EditorLayer::DrawVolumeProfile(bool inlineEdit)
    {
        if (m_VolumePath.empty())
        {
            ImGui::TextDisabled("Open a volume profile");
            return;
        }
        ImGui::TextUnformatted(m_VolumePath.filename().string().c_str());
        if (ImGui::Button("Save"))
        {
            m_VolumeProfile.Validate();
            std::ofstream stream(m_VolumePath);
            stream << SerializeVolumeProfile(m_VolumeProfile);
            stream.close();
            m_VolumeStatus = stream ? BuildSavedSource(m_AssetImports.get(), m_VolumePath) : "Save failed";
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(m_VolumeStatus.c_str());
        if (inlineEdit || PropertyGrid::BeginCard("VolumeProfile", ICON_FA_CUBE, "Volume Profile"))
            ComponentEditors::DrawVolumeProfile(m_VolumeProfile, m_PropertiesPanel);
        if (!inlineEdit)
            PropertyGrid::EndCard();
    }

    void EditorLayer::CreateAudioAttenuation(const std::filesystem::path& directory)
    {
        auto created = AudioAttenuationEditing::CreateAttenuationFile(directory, "NewAudioAttenuation");
        if (const auto* error = std::get_if<AssetError>(&created))
            return Record(*error);
        const auto file = std::get<std::filesystem::path>(created);
        BuildSavedSource(m_AssetImports.get(), file);
        if (m_AudioAttenuationPanel.Open(file))
            m_Panels.Open(PanelID::AudioAttenuation);
        m_ContentBrowserPanel.Reveal(file);
    }

    void EditorLayer::CreateMusicSet(const std::filesystem::path&              directory,
                                     const std::vector<std::filesystem::path>& clips)
    {
        MusicSetData data;
        std::string  stem = "NewMusicSet";
        if (!clips.empty())
        {
            // Each file's published AudioClip, in the order selected.
            const auto registry = m_AssetImports ? m_AssetImports->GetRuntimeAssetRegistry() : nullptr;
            if (!registry)
                return;
            const auto           choices = CollectAssetChoices(*registry);
            std::vector<AssetID> ids;
            for (const auto& file : clips)
            {
                std::error_code error;
                const auto      path = std::filesystem::weakly_canonical(file, error);
                for (const auto& choice : choices)
                    if (choice.Type == AssetType::AudioClip && choice.SourcePath == path)
                    {
                        AssetChoiceImport::Get().Use(choice);
                        ids.push_back(choice.ID);
                        break;
                    }
            }
            if (ids.empty())
                return Record(
                    AssetError {AssetErrorCode::NotFound, "These audio files are not in the project"});
            stem = clips.front().stem().u8string();
            data = MusicSetEditing::FromClips(ids, stem);
        }
        auto created = MusicSetEditing::CreateMusicSetFile(directory, stem, data);
        if (const auto* error = std::get_if<AssetError>(&created))
            return Record(*error);
        const auto file = std::get<std::filesystem::path>(created);
        BuildSavedSource(m_AssetImports.get(), file);
        if (m_MusicSetPanel.Open(file))
            m_Panels.Open(PanelID::MusicSet);
        m_ContentBrowserPanel.Reveal(file);
    }

    AssetID EditorLayer::FindPublishedModel(SourceAssetID source) const
    {
        for (const auto& record : m_AssetImports->GetRuntimeAssetRegistry()->GetAllProducts())
            if (record.Metadata.assetID.GetSourceID() == source && record.Metadata.Type == AssetType::Model &&
                record.Target == EditorAssetTarget)
                return record.Metadata.assetID;
        return {};
    }

    std::optional<SourceAssetID> EditorLayer::FindModelSource(const std::filesystem::path& file)
    {
        if (!m_AssetImports)
            return std::nullopt;
        auto sources = m_AssetImports->GetSources();
        if (const auto* error = std::get_if<AssetError>(&sources))
        {
            Record(*error);
            return std::nullopt;
        }
        std::error_code error;
        const auto      dropped = std::filesystem::weakly_canonical(file, error);
        const auto&     root    = m_AssetImports->GetConfig().AssetDirectory;
        for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
        {
            if (!source.Exists ||
                std::filesystem::weakly_canonical(m_AssetImports->ResolveSourcePath(source.Path), error) != dropped)
                continue;
            const auto importer = CreateDefaultImporterRegistry();
            const auto selected = std::get<ImporterRegistry>(importer).Resolve(file, source.Import.Importer);
            if (std::holds_alternative<AssetError>(selected) ||
                std::get<RegisteredImporter>(selected).Name != "ModelImporter")
                return std::nullopt;
            return source.sourceAssetID;
        }
        return std::nullopt;
    }

    void EditorLayer::PlaceAsset(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position)
    {
        if (!m_AssetImports || !m_ActiveScene)
            return;
        if (AudioEditing::IsAudioFile(file))
        {
            PlaceAudio(file, parent, position);
            return;
        }
        auto        snapshot = m_AssetImports->GetSnapshot();
        const auto* state    = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        // What the file is can be asked once the import in progress is done, e.g. the check at project open.
        if (m_PendingPlacement || !state || state->State == EditorAssetImportState::Building)
        {
            m_Drops.push_back({file, parent ? parent.GetUUID() : UUID(0), position});
            return;
        }
        const auto source = FindModelSource(file);
        if (!source)
        {
            OpenImporter(file); // Not a model: show it in the import panel instead.
            return;
        }
        // Always build: it is quick when up to date and picks up edited sources.
        m_PendingPlacement         = *source;
        m_PendingPlacementParent   = parent ? parent.GetUUID() : UUID(0);
        m_PendingPlacementPosition = position;
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        auto started   = m_AssetImports->Start(*source, options);
        if (const auto* failure = std::get_if<AssetError>(&started))
        {
            Record(*failure);
            m_PendingPlacement.reset();
        }
    }

    void EditorLayer::DropAssets(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position)
    {
        const auto files = m_ContentBrowserPanel.Dragged(file);
        if (files.size() == 1)
            return PlaceAsset(file, parent, position);
        std::vector<std::filesystem::path> imported;
        for (const auto& item : files)
            if (AudioEditing::IsAudioFile(item) || Browser::KindOf(item, false) == Browser::AssetKind::Model)
                PlaceAsset(item, parent, position);
            else if (m_ContentBrowserPanel.CanImport(item))
                imported.push_back(item);
        m_SceneAssetImports.Request(imported);
    }

    void EditorLayer::PlaceNextDrop()
    {
        if (m_Drops.empty() || !m_AssetImports || !m_ActiveScene || m_PendingPlacement)
            return;
        auto snapshot = m_AssetImports->GetSnapshot();
        if (const auto* state = std::get_if<EditorAssetImportSnapshot>(&snapshot);
            !state || state->State == EditorAssetImportState::Building)
            return;
        const auto drop = std::move(m_Drops.front());
        m_Drops.pop_front();
        PlaceAsset(drop.File, m_ActiveScene->GetEntityByUUID(drop.Parent), drop.Position);
    }

    void EditorLayer::PlaceAudio(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position)
    {
        m_PendingAudio.push_back({file, parent ? parent.GetUUID() : UUID(0), position, false});
        PlacePendingAudio();
    }

    void EditorLayer::PlacePendingAudio()
    {
        if (!m_AssetImports || !m_ActiveScene)
            return;
        auto        snapshot = m_AssetImports->GetSnapshot();
        const auto* state    = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        bool        busy     = !state || state->State == EditorAssetImportState::Building;
        for (auto it = m_PendingAudio.begin(); it != m_PendingAudio.end();)
        {
            // The clip keeps its ID through reimports, so a published one is placed at once.
            if (const AssetID clip = FindPublished(it->File, AssetType::AudioClip); clip.IsValid())
            {
                Entity entity = AudioEditing::PlaceAudioSource(*m_ActiveScene,
                                                               clip,
                                                               it->File.stem().u8string(),
                                                               m_ActiveScene->GetEntityByUUID(it->Parent),
                                                               it->Position);
                m_HierarchyPanel.SetSelected(entity);
                it = m_PendingAudio.erase(it);
                continue;
            }
            if (it->Started)
            {
                if (busy)
                {
                    ++it;
                    continue;
                }
                Record(AssetError {AssetErrorCode::InvalidData,
                                   it->File.filename().u8string() +
                                       " could not be imported; the import panel shows why."});
                it = m_PendingAudio.erase(it);
                continue;
            }
            if (busy)
            {
                ++it; // Imported after the build in progress, which also owns the list of sources.
                continue;
            }
            std::optional<SourceAssetID> source;
            std::error_code              error;
            const auto                   dropped = std::filesystem::weakly_canonical(it->File, error);
            if (auto  sources = m_AssetImports->GetSources();
                auto* list    = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
                for (const auto& candidate : *list)
                    if (candidate.Exists && std::filesystem::weakly_canonical(
                                                m_AssetImports->ResolveSourcePath(candidate.Path), error) == dropped)
                        source = candidate.sourceAssetID;
            if (!source)
            {
                Record(
                    AssetError {AssetErrorCode::NotFound, it->File.filename().u8string() + " is not in the project"});
                it = m_PendingAudio.erase(it);
                continue;
            }
            AssetBuildOptions options;
            options.Target = EditorAssetTarget;
            auto started   = m_AssetImports->Start(*source, options);
            if (const auto* failure = std::get_if<AssetError>(&started))
            {
                Record(*failure);
                it = m_PendingAudio.erase(it);
                continue;
            }
            it->Started = true;
            busy        = true;
            ++it;
        }
    }

    void EditorLayer::ExtractMaterials(const std::filesystem::path& file)
    {
        const auto source = FindModelSource(file);
        if (!source)
        {
            Record(AssetError {AssetErrorCode::InvalidArgument, "Not a model source: " + file.filename().u8string()});
            return;
        }
        std::error_code error;
        const auto      folder =
            std::filesystem::weakly_canonical(file, error).parent_path().lexically_relative(
                std::filesystem::weakly_canonical(m_AssetImports->GetConfig().AssetDirectory, error)) /
            "Materials";
        auto result = m_AssetImports->ExtractModelMaterials(*source, folder);
        if (const auto* failure = std::get_if<AssetError>(&result))
        {
            Record(*failure);
            return;
        }
        const auto& extracted = std::get<ModelMaterialExtractionResult>(result);
        for (const auto& created : extracted.Created)
            CLIENT_INFO_TAG("Editor", "Extracted material {}", created.File.u8string());
        if (extracted.Error)
            Record(*extracted.Error);
        else if (extracted.Created.empty())
            Record(AssetError {AssetErrorCode::InvalidArgument, "Every material of this model already uses a project material"});
        if (extracted.RemapsApplied && !extracted.Created.empty())
        {
            AssetBuildOptions options;
            options.Target = EditorAssetTarget;
            if (auto started = m_AssetImports->Start(*source, options); std::holds_alternative<AssetError>(started))
                Record(std::get<AssetError>(started));
        }
        m_ContentBrowserPanel.Refresh();
        OpenImporter(file); // Shows the slots and the build result.
    }

    Ref<Texture2D> EditorLayer::MaterialThumbnail(const std::filesystem::path& file, uint32_t size)
    {
        KANS_PROFILE_SCOPE("Material thumbnail");
        return m_MaterialThumbnails ? m_MaterialThumbnails->Get(file, size) : nullptr;
    }

    void EditorLayer::UpdateMaterialThumbnails()
    {
        if (!m_AssetImports || !m_Assets || !m_MaterialThumbnails)
            return;
        const auto snapshot = m_AssetImports->GetSnapshot();
        const auto* status = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        m_MaterialThumbnails->Update(status && status->State != EditorAssetImportState::Building,
                                    [this](AssetID id, uint32_t size) -> std::vector<uint8_t> {
            if (!m_Assets->Request<MaterialDataAsset>(id).IsReady())
                return {};
            MaterialPreviewOptions options;
            options.Size = {size, size};
            if (auto image = m_ThumbnailRenderer->RenderThumbnail(id, options))
                return std::move(image->Pixels);
            return {};
        });
    }

    AssetID EditorLayer::FindMaterial(const std::filesystem::path& file)
    {
        std::error_code error;
        const auto      wanted = std::filesystem::weakly_canonical(file, error);
        for (const auto& choice : m_PropertiesPanel.AssetChoices())
            if (choice.Type == AssetType::Material && choice.SourcePath == wanted)
            {
                AssetChoiceImport::Get().Use(choice);
                return choice.ID;
            }
        return {};
    }

    void EditorLayer::CreateMaterialInstance(const std::filesystem::path& file)
    {
        if (m_AssetImports && m_AssetImports->IsReadOnly(file))
        {
            Record(AssetError {AssetErrorCode::InvalidArgument, "Plugin content is read-only"});
            return;
        }
        const AssetID parent = FindMaterial(file);
        if (!parent.IsValid())
        {
            Record(AssetError {AssetErrorCode::NotFound, "This material is not in the project"});
            return;
        }
        if (const auto target = WriteMaterialInstance(parent, file.parent_path(), file.stem().u8string());
            !target.empty())
            OpenMaterial(target);
    }

    std::filesystem::path
    EditorLayer::WriteMaterialInstance(AssetID parent, const std::filesystem::path& directory, const std::string& stem)
    {
        std::filesystem::path target;
        for (int index = 0; index < 1000; ++index)
        {
            target = directory / (stem + "_Instance" + (index ? std::to_string(index) : std::string()) + ".material");
            std::error_code error;
            if (!std::filesystem::exists(target, error))
                break;
        }
        MaterialSource source;
        source.Name   = target.stem().u8string();
        source.Parent = parent;
        {
            std::ofstream output(target, std::ios::binary | std::ios::trunc);
            output << SerializeMaterialSource(source);
            if (!output)
            {
                Record(AssetError {AssetErrorCode::IoError, "Cannot write " + target.u8string()});
                return {};
            }
        }
        Record(m_AssetImports->RefreshSources());
        auto sources = m_AssetImports->GetSources();
        if (const auto* list = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
        {
            std::error_code error;
            for (const auto& meta : *list)
                if (std::filesystem::weakly_canonical(m_AssetImports->ResolveSourcePath(meta.Path), error) ==
                    std::filesystem::weakly_canonical(target, error))
                {
                    AssetBuildOptions options;
                    options.Target = EditorAssetTarget;
                    if (auto started = m_AssetImports->Start(meta.sourceAssetID, options);
                        std::holds_alternative<AssetError>(started))
                        Record(std::get<AssetError>(started));
                }
        }
        m_ContentBrowserPanel.Refresh();
        return target;
    }

    void EditorLayer::CreateSlotInstance(AssetID parent, const std::filesystem::path& source, const SlotParts& parts)
    {
        if (!m_AssetImports)
            return;
        // A material inside a model is named after the model and the material.
        std::string stem = source.stem().u8string();
        if (source.extension() != ".material" && m_Assets)
            if (const auto material = m_Assets->Request<MaterialDataAsset>(parent);
                material.IsReady() && !material.Asset->GetData().Name.empty())
            {
                std::string name = material.Asset->GetData().Name;
                for (char& c : name)
                    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || (c & 0x80)))
                        c = '_';
                stem += "_" + name;
            }
        const auto target = WriteMaterialInstance(parent, source.parent_path(), stem);
        if (target.empty())
            return;
        m_PendingSlotInstances.push_back({target, parts});
        OpenMaterial(target);
    }

    void EditorLayer::AssignPendingSlotInstances()
    {
        auto assigned = [&](const auto& pending) {
            const AssetID instance = FindMaterial(pending.first);
            if (!instance.IsValid())
                return false;
            if (m_ActiveScene)
                for (const auto& [id, slot] : pending.second)
                    if (Entity entity = m_ActiveScene->GetEntityByUUID(id))
                        AssignMaterial(*m_ActiveScene, entity, slot, instance);
            return true;
        };
        m_PendingSlotInstances.erase(
            std::remove_if(m_PendingSlotInstances.begin(), m_PendingSlotInstances.end(), assigned),
            m_PendingSlotInstances.end());
    }

    bool EditorLayer::BakeProbes(UUID only, bool start, bool volume)
    {
        if (!m_Viewport || !m_ActiveScene || !m_AssetImports || m_Play.IsActive() || m_ProbeBake.Progress ||
            m_ScenePath.empty())
            return false;
        auto& world = m_ActiveScene->GetRenderWorld();
        bool  reflections =
            world.Settings.ReflectionProbes.Enabled && m_Viewport->GetRenderer()->GetDevice()->SupportsCubeArrays();
        bool volumes = world.Settings.IrradianceVolumes.Enabled;
        if (only ? !(volume ? volumes : reflections) : !(volumes || reflections))
            return false;
        if (!start)
            return true;
        auto& job  = m_ProbeBake;
        job.Owner  = m_ActiveScene;
        job.Folder = ProbeBake::Folder(m_ScenePath);
        ProbeBake::QueueLighting(
            world, reflections && !volume, volumes && (!only || volume), only, job.Queue, job.Volumes);
        job.Total = job.Queue.size() + job.Volumes.size();
        job.Progress =
            m_Progress.Begin(EditorProgressCategory::Import, "Bake Lighting", [this] { m_ProbeBake.Cancelled = true; });
        try
        {
            std::filesystem::create_directories(job.Folder);
            if (!only)
            {
                ProbeBake::RemoveOrphans(*m_ActiveScene, job.Folder);
                auto folder = ProbeBake::VolumeFolder(m_ScenePath);
                if (std::filesystem::exists(folder))
                    ProbeBake::RemoveOrphans(*m_ActiveScene, folder, true);
                Record(m_AssetImports->RefreshSources());
            }
        }
        catch (const std::exception& e)
        {
            m_Progress.Finish(job.Progress, EditorProgressState::Failed, e.what());
            job = {};
            return false;
        }
        return true;
    }

    void EditorLayer::PumpProbeBake()
    {
        auto& job = m_ProbeBake;
        if (!job.Progress)
            return;
        if (job.Cancelled || !m_AssetImports || job.Owner.lock() != m_ActiveScene || m_Play.IsActive())
        {
            try
            {
                if (job.Rollback)
                {
                    job.Rollback();
                    if (m_AssetImports && job.Owner.lock() == m_ActiveScene)
                        Record(m_AssetImports->RefreshSources());
                }
                m_Progress.Finish(job.Progress, EditorProgressState::Cancelled);
            }
            catch (const std::exception& error)
            {
                m_Progress.Finish(job.Progress, EditorProgressState::Failed, error.what());
            }
            job = {};
            return;
        }
        auto snapshot = m_AssetImports->GetSnapshot();
        auto state    = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        if (!state || state->State == EditorAssetImportState::Building)
            return;
        try
        {
            if (!job.Pending.empty())
            {
                auto asset = FindPublished(job.Pending, AssetType::Texture);
                if (state->State != EditorAssetImportState::Succeeded || !asset.IsValid())
                    throw std::runtime_error("Could not publish baked lighting");
                if (job.VolumePhase)
                    ProbeBake::AssignVolume(*m_ActiveScene, job.Queue.front(), asset, job.Signature);
                else
                    ProbeBake::Assign(*m_ActiveScene, job.Queue.front(), asset, job.Signature);
                job.Pending.clear();
                job.Queue.pop_front();
            }
            if (ProbeBake::BeginVolumes(job.Queue, job.Volumes))
            {
                job.VolumePhase = true;
                job.Folder      = ProbeBake::VolumeFolder(m_ScenePath);
            }
            if (job.Queue.empty())
            {
                if (job.Rollback) m_History.Record(*m_ActiveScene);
                m_Progress.Finish(job.Progress, EditorProgressState::Succeeded);
                job = {};
                return;
            }
            UUID id     = job.Queue.front();
            auto entity = m_ActiveScene->GetEntityByUUID(id);
            if (!entity || !(job.VolumePhase ? entity.HasComponent<IrradianceVolumeComponent>() :
                                               entity.HasComponent<ReflectionProbeComponent>()))
            {
                job.Bake.reset();
                job.Queue.pop_front();
                return;
            }
            auto        renderer = m_Viewport->GetRenderer();
            auto&       world    = m_ActiveScene->GetRenderWorld();
            auto        path     = ProbeBake::Product(job.Folder, id);
            auto        done     = job.Total - job.Queue.size() - job.Volumes.size();
            TextureData texture;
            if (job.VolumePhase)
            {
                if (!job.Bake)
                    job.Bake = std::make_shared<IrradianceBake>(renderer->BeginIrradianceBake(world, id));
                auto& bake     = *job.Bake;
                bool  complete = renderer->AdvanceIrradianceBake(world, bake);
                m_Progress.Update(job.Progress,
                                  "Irradiance volume " + std::to_string(bake.Samples.size()) + "/" +
                                      std::to_string(bake.Grid.Count()),
                                  done,
                                  job.Total,
                                  double(bake.Samples.size()) / bake.Grid.Count());
                if (!complete)
                    return;
                job.Signature = bake.Signature;
                texture       = bake.Finish();
                job.Bake.reset();
            }
            else
            {
                job.Signature =
                    entity.GetComponent<ReflectionProbeComponent>().Signature(m_ActiveScene->GetWorldTransform(entity));
                m_Progress.Update(job.Progress, path.filename().string(), done, job.Total);
                texture = renderer->BakeReflectionProbe(world, id);
            }
            job.Pending  = path;
            if (job.VolumePhase)
                ProbeBake::Remember<IrradianceVolumeComponent>(job.Rollback, job.Owner, entity, path);
            else
                ProbeBake::Remember<ReflectionProbeComponent>(job.Rollback, job.Owner, entity, path);
            ProbeBake::Save(job.Pending, texture);
            auto refresh = m_AssetImports->RefreshSources();
            if (auto error = std::get_if<AssetError>(&refresh))
                throw std::runtime_error(error->Message);
            auto started = StartSavedSource(*m_AssetImports, job.Pending);
            if (auto error = std::get_if<AssetError>(&started))
                throw std::runtime_error(error->Message);
        }
        catch (const std::exception& e)
        {
            if (job.Rollback)
            {
                try
                {
                    job.Rollback();
                    Record(m_AssetImports->RefreshSources());
                }
                catch (const std::exception& rollback)
                {
                    m_Progress.Finish(job.Progress, EditorProgressState::Failed, rollback.what());
                    job = {};
                    return;
                }
            }
            m_Progress.Finish(job.Progress, EditorProgressState::Failed, e.what());
            job = {};
        }
    }

    void EditorLayer::PlacePendingModel()
    {
        if (!m_PendingPlacement || !m_ActiveScene)
            return;
        const auto source = *m_PendingPlacement;
        m_PendingPlacement.reset();
        const AssetID model = FindPublishedModel(source);
        if (!model.IsValid())
            return; // The import failed; the import panel shows why.
        std::string name = "Model";
        if (auto  sources = m_AssetImports->GetSources();
            auto* list    = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& metadata : *list)
                if (metadata.sourceAssetID == source)
                    name = metadata.Path.GetPath().stem().u8string();
        // The instance's parts appear once the prefab system has the prefab's data.
        auto entity = m_ActiveScene->InstantiatePrefab(model, {}, m_PendingPlacementParent);
        entity.GetComponent<TagComponent>().Tag = name;
        if (m_PendingPlacementPosition)
        {
            // Keep the model's world position under the parent.
            glm::mat4 world = m_ActiveScene->GetWorldTransform(entity);
            world[3]        = glm::vec4(*m_PendingPlacementPosition, 1.0f);
            m_ActiveScene->SetWorldTransform(entity, world);
        }
        m_PendingPlacementParent = 0;
        m_PendingPlacementPosition.reset();
        m_HierarchyPanel.SetSelected(entity);
    }

    static Bounds SceneViewBounds(Scene& scene)
    {
        Bounds bounds;
        for (Entity root : scene.GetRootEntities())
            bounds.Expand(scene.GetWorldBounds(root));
        return bounds;
    }

    static void AlignView(ViewportPanel& panel, Scene& scene, Entity entity, const Bounds& bounds)
    {
        auto* projection = entity.HasComponent<CameraComponent>() ?
                               &entity.GetComponent<CameraComponent>().SceneCamera : nullptr;
        panel.GetCamera().AlignPose(scene.GetWorldTransform(entity), bounds, projection);
        panel.SetCameraState({panel.GetCamera().GetState()});
    }

    void EditorLayer::UpdateFirstView()
    {
        if (!m_PendingView)
            return;
        const auto& pending = *m_PendingView;
        if (m_Play.IsActive() || pending.Version != m_History.Version() ||
            std::chrono::steady_clock::now() >= pending.Deadline || pending.Initial != m_ViewportPanel.GetCameraState())
        {
            m_PendingView.reset();
            return;
        }
        const Bounds bounds = SceneViewBounds(*m_ActiveScene);
        if (!bounds.IsValid())
            return;
        if (auto camera = m_ActiveScene->GetCameraEntity())
            AlignView(m_ViewportPanel, *m_ActiveScene, camera, bounds);
        else
        {
            auto& view = m_ViewportPanel.GetCamera();
            view.SetRotation(pending.Direction.Yaw, pending.Direction.Pitch);
            view.Focus(bounds.Center(), bounds.Radius() < 0.5f ? 0.5f : bounds.Radius());
        }
        m_PendingView.reset();
    }

    bool EditorLayer::CanAlign(bool moveEntity)
    {
        Entity entity = m_HierarchyPanel.GetSelected();
        if (!m_ActiveScene || m_Play.IsActive() || !entity || m_HierarchyPanel.SelectionSize() != 1 ||
            !entity.HasComponent<TransformComponent>())
            return false;
        if (!moveEntity)
            return true;
        if (entity.HasComponent<PrefabOwnedComponent>() || m_Viewport->HiddenInEditor().count(entity.GetUUID()))
            return false;
        Entity parent = m_ActiveScene->GetParent(entity);
        return !parent || std::abs(glm::determinant(glm::mat3(m_ActiveScene->GetWorldTransform(parent)))) > 1e-10f;
    }

    void EditorLayer::AlignSelection(bool moveEntity)
    {
        if (!CanAlign(moveEntity))
            return;
        m_PendingView.reset();
        Entity entity = m_HierarchyPanel.GetSelected();
        if (!moveEntity)
        {
            AlignView(m_ViewportPanel, *m_ActiveScene, entity, SceneViewBounds(*m_ActiveScene));
            return;
        }
        m_History.Record(*m_ActiveScene);
        const auto world = m_ActiveScene->GetWorldTransform(entity);
        auto aligned = glm::inverse(m_ViewportPanel.GetCamera().GetViewMatrix());
        for (int axis = 0; axis < 3; ++axis)
            aligned[axis] *= glm::length(glm::vec3(world[axis]));
        m_ActiveScene->SetWorldTransform(entity, aligned);
        m_History.Record(*m_ActiveScene);
    }

    std::variant<std::monostate, AssetError> EditorLayer::ActivateScene(Ref<Scene> scene, std::filesystem::path path)
    {
        KANS_PROFILE_SCOPE("Activate scene");
        if (!scene || !m_Viewport)
            return AssetError {AssetErrorCode::InvalidArgument, "Scene/renderer unavailable"};
        const auto viewport = m_Viewport->GetSize();
        scene->OnViewportResize(std::max(1u, viewport.x), std::max(1u, viewport.y));
        SaveViewState(); // The scene being left keeps its camera.
        // Leaving a playing scene drops its runtime state; the edit-time state is not kept.
        if (m_ActiveScene)
        {
            m_Play.Discard(*m_ActiveScene);
            m_ActiveScene->SetAudioEngine(nullptr); // The new scene takes it on the next update.
        }
        m_PendingAudio.clear(); // Its parents belong to the scene being left.
        m_Drops.clear();
        FinishClothPaint();
        m_PendingCloth.clear();
        m_VideoPreview.End();
        m_PendingVideoTargets.Clear();
        // It renders the scene being left; the designer renders the new one when shown.
        m_UIDesigner.ClearSceneBackdrop();
        m_UIDesignerScene.reset();
        m_ActiveScene = std::move(scene);
        auto visibilityKey = EditorVisibilityStore::ProjectKey(path, KansFileSystem::GetProjectRoot());
        m_PendingView.reset();
        const auto saved = m_ViewState ?
            m_ViewState->BindScene(EditorVisibilityStore::SceneKey(*m_ActiveScene, visibilityKey)) : std::nullopt;
        const bool firstView = !path.empty() && path != m_ScenePath && !saved;
        if (saved)
            m_ViewportPanel.SetCameraState(*saved);
        m_Viewport->SetScene(m_ActiveScene, std::move(visibilityKey));
        m_HierarchyPanel.SetScene(m_ActiveScene);
        m_ViewportPanel.SetContext(m_ActiveScene, m_Viewport.get());
        m_CameraEntity       = {};
        m_SecondCameraEntity = {};
        m_ScenePath          = std::move(path);
        std::error_code timeError;
        m_SceneDiskTime = std::filesystem::last_write_time(m_ScenePath, timeError);
        m_History.Reset(*m_ActiveScene);
        if (firstView)
        {
            const auto direction = m_ViewportPanel.GetCamera().GetState();
            m_ViewportPanel.SetCameraState({EditorCamera().GetState()});
            if (auto camera = m_ActiveScene->GetCameraEntity())
                AlignView(m_ViewportPanel, *m_ActiveScene, camera, {});
            m_PendingView = PendingView {m_ViewportPanel.GetCameraState(), direction,
                                        std::chrono::steady_clock::now() + std::chrono::seconds(5), m_History.Version()};
            UpdateFirstView();
        }
        m_EditPending = false;
        return std::monostate {};
    }

    std::variant<std::monostate, AssetError> EditorLayer::NewScene()
    {
        if (m_TestStep)
            return AssetError {AssetErrorCode::InvalidArgument, "Finish or cancel tests first"};
        CancelSceneOpen();
        return ActivateScene(CreateRef<Scene>(), {});
    }

    namespace
    {
        std::variant<std::filesystem::path, AssetError> SceneFilePath(const EditorAssetImportService* project,
                                                                      const std::filesystem::path&    path)
        {
            if (path.empty() || path.extension() != ".kans")
                return AssetError {AssetErrorCode::InvalidArgument, "Choose a .kans scene file"};
            std::error_code error;
            auto            root = project ? project->GetConfig().RootDirectory : std::filesystem::current_path(error);
            if (error)
                return AssetError {AssetErrorCode::IoError, error.message()};
            return (root / path).lexically_normal();
        }
    } // namespace

    std::variant<std::monostate, AssetError> EditorLayer::OpenScene(const std::filesystem::path& path)
    {
        if (m_TestStep)
            return AssetError {AssetErrorCode::InvalidArgument, "Finish or cancel tests first"};
        KANS_PROFILE_SCOPE("Open scene");
        auto resolved = SceneFilePath(m_AssetImports.get(), path);
        if (const auto* error = std::get_if<AssetError>(&resolved))
            return *error;
        auto       fullPath = std::get<std::filesystem::path>(std::move(resolved));
        const auto filename = fullPath.filename().u8string();
        KANS_PROFILE_TEXT(filename.data(), filename.size());
        CancelSceneOpen();
        if (!OffscreenSession::Current && AsyncSceneOpenEnabled())
        {
            m_SceneOpenVersion = m_History.Version();
            m_SceneOpen.Open(std::move(fullPath));
            return std::monostate {};
        }
        auto candidate = SceneSerializer::DeserializeChecked(fullPath);
        if (const auto* error = std::get_if<AssetError>(&candidate))
            return *error;
        return FinishOpenScene(std::get<Ref<Scene>>(std::move(candidate)), std::move(fullPath));
    }

    void EditorLayer::CancelSceneOpen()
    {
        m_SceneOpen.Cancel();
        m_OpeningScene.reset();
        m_OpeningScenePath.clear();
        m_OpeningMaterials.clear();
        m_SceneOpenTotal = m_SceneOpenPending = 0;
    }

    void EditorLayer::PumpSceneOpen()
    {
        if (!m_SceneOpen.IsOpening() && !m_OpeningScene)
        {
            m_SceneOpen.Poll(); // Reap a cancelled read.
            return;
        }
        KANS_PROFILE_SCOPE("Advance editor scene open");
        if (auto result = m_SceneOpen.Poll())
        {
            if (const auto* error = std::get_if<AssetError>(&result->SceneDocument))
            {
                Record(*error);
                return;
            }
            const auto& document  = std::get<std::shared_ptr<const YAML::Node>>(result->SceneDocument);
            auto        candidate = SceneSerializer::DeserializeNodeChecked(*document);
            if (const auto* error = std::get_if<AssetError>(&candidate))
            {
                Record(*error);
                return;
            }
            m_OpeningScene     = std::get<Ref<Scene>>(std::move(candidate));
            m_OpeningScenePath = std::move(result->Path);
            m_OpeningScene->SetPrefabAssetManager(m_Assets.get());
            m_OpeningScene->BeginLoad({}, false);
            const auto state = m_OpeningScene->GetLoadState();
            for (const auto& [key, failure] : state.Assets.Items)
                if (!failure && (key.second == AssetType::Material || key.second == AssetType::Shader))
                    m_OpeningMaterials.push_back(key);
            return;
        }
        if (!m_OpeningScene)
            return;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
        m_OpeningScene->PumpLoad(deadline);
        const auto state = m_OpeningScene->GetLoadState();
        const auto& cache = m_Viewport->GetAssetCache();
        if (state.IsReady() && cache)
            while (!m_OpeningMaterials.empty() && std::chrono::steady_clock::now() < deadline)
            {
                const auto [id, type] = m_OpeningMaterials.front();
                if (type == AssetType::Shader)
                    cache->GetShader(id);
                else
                    cache->GetMaterialBindings(id);
                m_OpeningMaterials.pop_front();
            }
        m_SceneOpenPending = state.PendingCount() + (cache ? m_OpeningMaterials.size() : 0);
        m_SceneOpenTotal   = (std::max)(m_SceneOpenTotal, m_SceneOpenPending);
        if (m_SceneOpenPending && !state.HasFailures())
            return;
        m_OpeningMaterials.clear();
        auto path     = std::exchange(m_OpeningScenePath, {});
        auto scene    = std::move(m_OpeningScene);
        auto activate = [this, scene = std::move(scene), path]() mutable {
            Record(FinishOpenScene(std::move(scene), std::move(path)));
        };
        if (m_History.Version() != m_SceneOpenVersion || m_EditPending)
            ConfirmDiscard("opening " + path.filename().u8string(), std::move(activate));
        else
            activate();
    }

    std::variant<std::monostate, AssetError> EditorLayer::FinishOpenScene(Ref<Scene> scene, std::filesystem::path path)
    {
        auto activated = ActivateScene(std::move(scene), std::move(path));
        if (!std::holds_alternative<std::monostate>(activated))
            return activated;
        if (!OffscreenSession::Current && AsyncSceneOpenEnabled())
            m_Viewport->BeginSceneRenderPreparation();
        // Post-processing comes from the scene settings; the editor view starts with the scene
        // camera's anti-aliasing, which the viewport's camera menu can still change.
        if (Entity camera = m_ActiveScene->GetCameraEntity())
        {
            m_ViewportPanel.GetCamera().SetUpscaling(camera.GetComponent<CameraComponent>().SceneCamera.GetUpscaling());
            m_ViewportPanel.GetCamera().SetAntiAliasing(
                camera.GetComponent<CameraComponent>().SceneCamera.GetAntiAliasing());
        }
        QueueMissingSceneAssets();
        return activated;
    }

    void EditorLayer::QueueMissingSceneAssets()
    {
        KANS_PROFILE_SCOPE("Queue missing scene assets");
        if (!m_AssetImports || !m_ActiveScene)
            return;
        Record(m_SceneAssetImports.Collect(*m_AssetImports, *m_ActiveScene));
        StartNextAutoImport();
    }

    void EditorLayer::StartNextAutoImport()
    {
        if (m_AssetImports && !m_PendingPlacement)
            Record(m_SceneAssetImports.StartNext(*m_AssetImports));
    }

    std::variant<std::monostate, AssetError> EditorLayer::SaveScene(const std::filesystem::path& path)
    {
        if (m_TestStep)
            return AssetError {AssetErrorCode::InvalidArgument, "Finish or cancel tests first"};
        if (m_AssetImports && m_AssetImports->IsReadOnly(path))
            return AssetError {AssetErrorCode::InvalidArgument, "Plugin content is read-only"};
        if (m_Play.IsActive())
            return AssetError {AssetErrorCode::InvalidArgument, "Stop play mode before saving the scene"};
        m_TimelinePanel.StopPreview(); // Saves the scene, not a previewed frame.
        auto resolved = SceneFilePath(m_AssetImports.get(), path);
        if (const auto* error = std::get_if<AssetError>(&resolved))
            return *error;
        auto fullPath = std::get<std::filesystem::path>(std::move(resolved));
        auto saved    = SceneSerializer(m_ActiveScene).SerializeChecked(fullPath);
        if (const auto* error = std::get_if<AssetError>(&saved))
            return *error;
        m_ScenePath = std::move(fullPath);
        std::error_code timeError;
        m_SceneDiskTime = std::filesystem::last_write_time(m_ScenePath, timeError);
        const auto sceneKey = EditorVisibilityStore::ProjectKey(m_ScenePath, KansFileSystem::GetProjectRoot());
        if (m_Viewport)
        {
            m_Viewport->Visibility().SetSceneKey(sceneKey);
            m_Viewport->Visibility().Save();
        }
        if (m_ViewState)
        {
            // Save As: the new file starts with the view it was saved from.
            m_ViewState->RenameScene(sceneKey);
            SaveViewState();
        }
        m_History.MarkSaved();
        // The launcher shows the project with the view it was saved from.
        if (m_Viewport && m_Viewport->RequestSnapshot())
            m_ThumbnailPending = true;
        return std::monostate {};
    }

    void EditorLayer::PollProjectThumbnail()
    {
        if (m_ThumbnailWrite.valid() &&
            m_ThumbnailWrite.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            if (auto error = m_ThumbnailWrite.get())
                CORE_WARN("Project thumbnail: {}", error->Message);
        if (!m_ThumbnailPending || !m_Viewport || m_ThumbnailWrite.valid())
            return;
        auto shot = m_Viewport->PollSnapshot();
        if (!shot)
        {
            m_ThumbnailPending = m_Viewport->HasPendingSnapshot();
            return;
        }
        m_ThumbnailPending = false;
        // Scaling and PNG encoding stay off the frame.
        m_ThumbnailWrite = std::async(std::launch::async, [config = m_ProjectConfig, shot = std::move(*shot)] {
            return WriteProjectThumbnail(config, shot.Pixels.data(), shot.Pixels.size(), shot.Width, shot.Height);
        });
    }

    void EditorLayer::Record(const std::variant<std::monostate, AssetError>& result)
    {
        if (const auto* error = std::get_if<AssetError>(&result))
        {
            m_SceneFileError = error->Message;
            CORE_ERROR("Editor: {}", error->Message);
        }
    }

    void EditorLayer::SaveCurrentScene()
    {
        if (m_ScenePath.empty())
            m_SceneDialog = SceneDialog::Save;
        else
            Record(SaveScene(m_ScenePath));
    }

    void EditorLayer::ConfirmDiscard(std::string what, std::function<void()> action)
    {
        // Play mode edits a copy; stopping restores the scene whose changes are at stake.
        if (m_Play.IsActive())
            StopPlay();
        m_Unsaved.Request(m_History.IsModified(), std::move(what), std::move(action));
        m_UnsavedPromptRequested = m_Unsaved.Asking();
    }

    void EditorLayer::DrawUnsavedPrompt()
    {
        if (m_UnsavedPromptRequested)
        {
            ImGui::OpenPopup("Unsaved Changes");
            m_UnsavedPromptRequested = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
        if (!ImGui::BeginPopupModal("Unsaved Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
            return;
        const auto scene = m_ScenePath.empty() ? std::string("the untitled scene") : m_ScenePath.filename().u8string();
        ImGui::Text("Save changes to %s before %s?", scene.c_str(), m_Unsaved.What().c_str());
        ImGui::TextDisabled("Your changes will be lost if you don't save them.");
        ImGui::Dummy({0, EditorTheme::Px(8.0f)});
        std::optional<UnsavedChanges::Choice> choice;
        const ImVec2 button {EditorTheme::Px(110.0f), 0.0f};
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Colors().Accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Colors().AccentHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorTheme::Colors().AccentPressed);
        if (ImGui::Button("Save", button) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
            choice = UnsavedChanges::Choice::Save;
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        if (ImGui::Button("Don't Save", button))
            choice = UnsavedChanges::Choice::Discard;
        ImGui::SameLine();
        if (ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            choice = UnsavedChanges::Choice::Cancel;
        if (choice)
        {
            ImGui::CloseCurrentPopup();
            m_Unsaved.Resolve(*choice, [this] {
                if (m_ScenePath.empty())
                {
                    // An untitled scene needs a name first; the action waits for that save.
                    m_SceneDialog = SceneDialog::Save;
                    return UnsavedChanges::SaveResult::NeedsPath;
                }
                auto saved = SaveScene(m_ScenePath);
                Record(saved);
                return std::holds_alternative<std::monostate>(saved) ? UnsavedChanges::SaveResult::Saved :
                                                                       UnsavedChanges::SaveResult::Failed;
            });
        }
        ImGui::EndPopup();
    }

    void EditorLayer::DrawSceneFileDialogs()
    {
        // Opened here, not where requested, so the popup shares this ID stack.
        if (m_SceneDialog != SceneDialog::None)
        {
            std::error_code error;
            const auto      root = m_AssetImports ? m_AssetImports->GetConfig().RootDirectory : std::filesystem::current_path(error);
            m_SceneFileDialog.Open(m_SceneDialog == SceneDialog::Open ? SceneFileDialog::Mode::Open : SceneFileDialog::Mode::Save,
                                   root,
                                   m_ScenePath.empty() ? KansFileSystem::GetAssetFolder() / "scenes" : m_ScenePath);
            m_SceneDialog = SceneDialog::None;
        }
        bool savedAs = false;
        m_SceneFileDialog.Draw([&](const std::filesystem::path& file) -> std::optional<std::string> {
            const bool saving = m_SceneFileDialog.GetMode() == SceneFileDialog::Mode::Save;
            auto       result = saving ? SaveScene(file) : OpenScene(file);
            if (const auto* error = std::get_if<AssetError>(&result))
                return error->Message;
            savedAs = saving;
            return std::nullopt;
        });
        // An action waiting for "Save" on an untitled scene goes on once it is saved, and is
        // dropped if the dialog was dismissed.
        if (savedAs)
            m_Unsaved.SavedAs();
        else if (m_Unsaved.WaitingForSaveAs() && !m_SceneFileDialog.IsOpen() && m_SceneDialog == SceneDialog::None)
            m_Unsaved.SaveCancelled();
        DrawUnsavedPrompt();
    }
    void EditorLayer::OpenPhysicsMaterial(const std::filesystem::path& file)
    {
        if (m_PhysicsMaterialPanel.IsDirty() && m_PhysicsMaterialPanel.GetFile() != file)
            m_PhysicsMaterialPanel.Save(); // Switching files keeps the edits instead of dropping them.
        if (m_PhysicsMaterialPanel.Open(file))
            m_Panels.Open(PanelID::PhysicsMaterial);
        else
            Record(AssetError {AssetErrorCode::InvalidData, "Cannot open " + file.filename().u8string()});
    }

    void EditorLayer::OpenVfxModule(const std::filesystem::path& file)
    {
        // A tab in the VFX Module editor's window or a major tab of the main window (focused when it is open).
        // A file that cannot be read opens a tab that says why; the console says it too.
        m_VfxModules.Open(file);
        if (!m_VfxModules.LastError().empty())
            Record(AssetError {AssetErrorCode::InvalidData, m_VfxModules.LastError()});
    }

    std::vector<std::pair<AssetID, std::filesystem::path>> EditorLayer::ProjectVfxAssets(AssetType type)
    {
        std::vector<std::pair<AssetID, std::filesystem::path>> r;
        if (!m_AssetImports)
            return r;
        // Also files that were never imported, by the ID their import gives them.
        for (const auto& choice : m_PropertiesPanel.AssetChoices())
            if (choice.Type == type)
                r.emplace_back(choice.ID, choice.SourcePath);
        return r;
    }

    Vfx::EmitterResolver EditorLayer::ProjectEmitterResolver()
    {
        // Compiles call it from their thread: it keeps its own list.
        return [emitters = ProjectVfxAssets(AssetType::VfxEmitter)](AssetID id) {
            for (const auto& [asset, path] : emitters)
                if (asset == id || asset.GetSourceID() == id.GetSourceID())
                    return Vfx::DecodeEmitter(YAML::LoadFile(path.string()));
            throw std::invalid_argument("Missing VFX emitter " + id.ToString());
        };
    }

    void EditorLayer::OpenVfxSystem(const std::filesystem::path& file)
    {
        // A tab in the VFX System editor's window or a major tab of the main window (focused when it is open).
        // A file that cannot be read opens a tab that says why; the console says it too.
        m_VfxSystems.Open(file);
        if (!m_VfxSystems.LastError().empty())
            Record(AssetError {AssetErrorCode::InvalidData, m_VfxSystems.LastError()});
    }

    void EditorLayer::BindVfxEditors()
    {
        // Each document is bound as it opens, with the project open then.
        m_VfxModules.SetConfigure([this](VfxModuleEditorPanel& panel) {
            panel.Bind(m_AssetImports.get());
            panel.SetOpenCallback([this](const std::filesystem::path& copy) { m_PendingVfxModules.push_back(copy); });
            if (m_AssetImports)
            {
                panel.SetProjectDirectory(m_AssetImports->GetConfig().AssetDirectory / "VFX");
                // The file of a project source, by source ID or path.
                const auto sources = [this]() {
                    auto listed = m_AssetImports->GetSources();
                    return std::holds_alternative<std::vector<SourceAssetMetadata>>(listed) ?
                               std::get<std::vector<SourceAssetMetadata>>(listed) :
                               std::vector<SourceAssetMetadata> {};
                };
                panel.SetModuleResolver([this, sources](AssetID id) {
                    for (const auto& source : sources())
                        if (source.sourceAssetID == id.GetSourceID())
                            return Vfx::DecodeModule(
                                YAML::LoadFile((m_AssetImports->ResolveSourcePath(source.Path)).string()));
                    throw std::invalid_argument("Missing VFX script " + id.ToString());
                });
                // Emitters and systems whose products depend on the module's products.
                panel.SetUsageQuery([this, sources](const std::filesystem::path& module) -> std::optional<std::vector<std::string>> {
                    auto registry = m_AssetImports->GetRuntimeAssetRegistry();
                    if (!registry)
                        return std::nullopt;
                    const auto     all = sources();
                    SourceAssetID  id;
                    std::error_code ec;
                    for (const auto& source : all)
                        if (std::filesystem::equivalent(m_AssetImports->ResolveSourcePath(source.Path), module, ec))
                            id = source.sourceAssetID;
                    if (!id.IsValid())
                        return std::nullopt;
                    std::set<SourceAssetID> users;
                    for (const auto& record : registry->GetAllProducts())
                        if (record.Metadata.Type == AssetType::VfxEmitter || record.Metadata.Type == AssetType::VfxSystem)
                            for (const auto& dependency : record.Metadata.Dependencies)
                                if (dependency.GetSourceID() == id)
                                    users.insert(record.Metadata.assetID.GetSourceID());
                    std::vector<std::string> names;
                    for (const auto& source : all)
                        if (users.count(source.sourceAssetID))
                            names.push_back(source.Path.ToString());
                    return names;
                });
            }
        });
        m_VfxSystems.SetConfigure([this](VfxSystemEditorPanel& panel) {
            panel.Bind(m_AssetImports.get());
            panel.SetOpenCallback([this](const std::filesystem::path& copy) { m_PendingVfxSystems.push_back(copy); });
            panel.SetOpenModuleCallback([this](const std::filesystem::path& module) { m_PendingVfxModules.push_back(module); });
            if (m_AssetImports)
            {
                panel.SetProjectDirectory(m_AssetImports->GetConfig().AssetDirectory / "VFX");
                panel.SetProjectModules([this] { return ProjectVfxAssets(AssetType::VfxModule); });
                panel.SetProjectEmitters([this] { return ProjectVfxAssets(AssetType::VfxEmitter); });
                // Parents and referenced emitters: the project's emitter sources, by product ID.
                panel.SetEmitterResolver(ProjectEmitterResolver());
            }
            // Each editor renders its preview through its own viewport client.
            panel.SetPreviewRenderer([this, client = std::shared_ptr<ViewportClient>()](
                                          const Ref<Scene>& scene, const EditorCamera& camera, glm::uvec2 size,
                                          const VfxSystemEditorPanel::PreviewLook& look) mutable {
                VfxSystemEditorPanel::PreviewFrame frame;
                if (!scene || !m_Viewport || !m_Assets)
                    return frame;
                if (!client)
                {
                    client = std::make_shared<ViewportClient>();
                    client->UseProjectSpotShadows = false;
                    client->SetAssetManager(m_Assets.get());
                }
                if (client->GetScene() != scene)
                {
                    if (m_ActiveScene && scene->GetRenderWorld().EnvironmentPath.empty())
                    {
                        scene->GetRenderWorld().EnvironmentPath = m_ActiveScene->GetRenderWorld().EnvironmentPath;
                        scene->GetRenderWorld().EnvironmentRoot = m_ActiveScene->GetRenderWorld().EnvironmentRoot;
                    }
                    client->SetScene(scene);
                    client->PrepareEnvironment();
                }
                GridSettings grid;
                grid.Enabled = look.Grid;
                client->SetGrid(grid);
                client->SetGizmo(look.Gizmo);
                client->Resize(size);
                client->RenderEditor(camera, "VFX preview");
                frame.Image              = client->GetOutput();
                frame.VfxGpuMilliseconds = VfxPreview::VfxGpuMilliseconds(client->GetLastResult().FrameStats);
                return frame;
            });
            // The preview's handles snap with the scene viewport's toolbar settings.
            panel.SetSnapSettings([this] { return m_ViewportPanel.ToolbarSettings(); });
            // The stack's asset pickers offer what Properties offers.
            panel.SetAssetChoices([this]() -> const std::vector<EditorAssetChoice>& { return m_PropertiesPanel.AssetChoices(); });
        });
    }

    void EditorLayer::BindVfxSceneHandles()
    {
        m_VfxSceneHandles.SetSource([this](AssetID system, bool forEditing) { return VfxSceneSource(system, forEditing); });
        m_ViewportPanel.SetVfxHandles(&m_VfxSceneHandles);
        m_PropertiesPanel.SetVfxHandles(&m_VfxSceneHandles);
    }

    VfxGizmos::SceneHandles::Source EditorLayer::VfxSceneSource(AssetID system, bool forEditing)
    {
        const auto file = SourceFileOf(system);
        if (file.empty())
            return {};
        const auto open = [&]() -> VfxGizmos::SceneHandles::Source {
            if (VfxSystemDocument* editor = m_VfxSystems.Find(file); editor && editor->IsOpen())
                return {&editor->Document(), &editor->GetContext(), true};
            return {};
        };
        // Edits go through the asset's system editor (opened for them): its undo, dirty marker and Save. It opens
        // without taking the front: the viewport the handles are dragged in stays shown.
        if (auto source = open(); source.Document)
            return source;
        if (forEditing)
        {
            if (!m_VfxSystems.OpenInBackground(file))
                Record(AssetError {AssetErrorCode::InvalidData, m_VfxSystems.LastError()});
            if (auto source = open(); source.Document)
                return source;
        }
        // Otherwise a read-only copy to draw the handles from.
        std::error_code e;
        const auto      written = std::filesystem::last_write_time(file, e);
        auto&           cached  = m_VfxSceneDocuments[file];
        if (!cached || cached->Written != written)
        {
            cached = std::make_unique<VfxSceneDocument>();
            cached->Library.Load(ProjectVfxAssets(AssetType::VfxModule));
            cached->Context.Modules  = &cached->Library;
            cached->Context.Emitters = ProjectEmitterResolver();
            cached->Written = written;
            if (cached->Document.Open(file))
            {
                cached.reset();
                return {};
            }
        }
        return {&cached->Document, &cached->Context, false};
    }

    void EditorLayer::DrawVfxDialogs()
    {
        // Opened after this frame's drawing: a duplicate, a module link of a system, a created file.
        if (auto created = m_VfxSystemCreate.Draw())
        {
            m_ContentBrowserPanel.Refresh();
            m_PendingVfxSystems.push_back(*created);
        }
        for (const auto& file : std::exchange(m_PendingVfxSystems, {}))
            OpenVfxSystem(file);
        if (auto created = m_VfxModuleCreate.Draw())
        {
            m_ContentBrowserPanel.Refresh();
            m_PendingVfxModules.push_back(*created);
        }
        for (const auto& file : std::exchange(m_PendingVfxModules, {}))
            OpenVfxModule(file);
    }

    void EditorLayer::CreateVideoTarget(Entity player, bool browserFolder)
    {
        if (!m_ActiveScene || !player || !player.HasComponent<VideoPlayerComponent>() || m_Play.IsActive() || !m_Assets)
            return;
        const auto& component = player.GetComponent<VideoPlayerComponent>();
        const auto  clip      = m_Assets->GetLoaded<VideoClipAsset>(component.Clip);
        if (!clip)
        {
            Record(AssetError {AssetErrorCode::NotFound, "The Video Player's clip is not loaded"});
            return;
        }
        const auto            source = SourceFileOf(component.Clip);
        std::filesystem::path directory =
            browserFolder || source.empty() ? m_ContentBrowserPanel.GetCurrentFolder() : source.parent_path();
        if (directory.empty() && m_AssetImports)
            directory = m_AssetImports->GetConfig().AssetDirectory;
        if (m_AssetImports && m_AssetImports->IsReadOnly(directory))
            directory = m_AssetImports->GetConfig().AssetDirectory;
        // "<clip>_Video.rendertexture", so the file says what plays into it.
        std::string stem =
            (source.empty() ? player.GetComponent<TagComponent>().Tag : source.stem().u8string()) + "_Video";
        for (char& c : stem)
            if (std::string("\\/:*?\"<>|").find(c) != std::string::npos)
                c = '_';
        auto created = VideoEditing::CreateRenderTextureFile(
            directory, stem, VideoEditing::VideoTargetSpecification(clip->GetData().Info));
        if (const auto* error = std::get_if<AssetError>(&created))
            return Record(*error);
        const auto file = std::get<std::filesystem::path>(created);
        CORE_INFO("{}: {}", file.filename().u8string(), BuildSavedSource(m_AssetImports.get(), file));
        m_PendingVideoTargets.Add(file, player.GetUUID());
        m_ContentBrowserPanel.Refresh();
    }

    void EditorLayer::AssignPendingVideoTargets()
    {
        if (!m_ActiveScene || m_PendingVideoTargets.Empty())
            return;
        // The assignment is one undoable step.
        if (m_PendingVideoTargets.Assign(
                *m_ActiveScene,
                [this](const std::filesystem::path& file) { return FindPublished(file, AssetType::Texture); }) &&
            !m_Play.IsActive())
            m_History.Record(*m_ActiveScene);
    }
} // namespace Kans
