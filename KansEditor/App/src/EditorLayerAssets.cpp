#include <imgui.h>
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <set>
#include <utility>
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"
#include "Kans3D/Asset/Storage/AssetProvider.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Audio/AudioSystem.h"
#include "UI/Windows/EditorTitle.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/WorkCancellation.h"
#include "Kans3D/ImGui/EditorTheme.h"
#include "Kans3D/ImGui/OffscreenSession.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/ProjectThumbnail.h"
#include "Kans3D/Project/RecentProjects.h"
#include "Kans3D/Project/ScriptPaths.h"
#include "Kans3D/Renderer/Renderer.h"
#include "Kans3D/Renderer/View/RenderWorld.h"
#include "Kans3D/Renderer/View/Sorting.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Tiles/TileSet.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/UI/StringTable.h"
#include "Components/ComponentEditors.h"
#include "Components/ReflectionProbeBake.h"
#include "Debug/CaptureControls.h"
#include "EditorLayer.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "KansEditorCore/Animation/ActionMarkerEditing.h"
#include "KansEditorCore/Assets/AssetChoiceNames.h"
#include "KansEditorCore/Assets/SurfaceShaderTemplate.h"
#include "KansEditorCore/Audio/AudioAttenuationEditing.h"
#include "KansEditorCore/Audio/AudioEditing.h"
#include "KansEditorCore/Audio/AudioEventEditing.h"
#include "KansEditorCore/Audio/MusicSetEditing.h"
#include "KansEditorCore/Components/MaterialAssignment.h"
#include "KansEditorCore/Components/ParticleSystemEditing.h"
#include "KansEditorCore/Launcher/LauncherModel.h"
#include "KansEditorCore/Physics/PhysicsEditing.h"
#include "KansEditorCore/Plugin/PluginPermission.h"
#include "KansEditorCore/Scene/EntityCreation.h"
#include "KansEditorCore/Scene/EntityNames.h"
#include "KansEditorCore/Scene/SceneOperations.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "Panels/Sprite/SpriteAnimationDocument.h"
#include "Panels/Sprite/SpriteAtlasDocument.h"
#include "Panels/Sprite/SpriteDocument.h"
#include "PrefabDocument.inl"
#include "UI/Fields/AssetChoiceRow.h"
#include "UI/Fields/Picker.h"
#include "UI/Fields/PropertyGrid.h"
#include "UI/Widgets/EditorIcons.h"

#include "AutosaveSources.inl"
#include "AutosaveRecovery.inl"

namespace Kans
{
    void EditorLayer::OpenSprite(const std::filesystem::path& file)
    {
        if (m_AssetImports && !file.empty() && !m_SpriteEditor.Focus(file))
        {
            if (file.extension() == ".spriteanim")
                m_SpriteEditor.Open(std::make_unique<SpriteAnimationDocument>(
                    *m_AssetImports,
                    m_SceneAssetImports,
                    m_ContentBrowserPanel,
                    [this] { return m_Assets.get(); },
                    file,
                    m_AssetTools.WorkingCopy(file, false)));
            else if (file.extension() == ".katlas")
                m_SpriteEditor.Open(std::make_unique<SpriteAtlasDocument>(*m_AssetImports, m_SceneAssetImports, file));
            else
            {
                auto document         = std::make_unique<SpriteDocument>(*m_AssetImports, m_SceneAssetImports, file);
                document->PlaceFigure = [this](const SpriteFigure& figure, bool addParts) {
                    if (!m_ActiveScene || PlayingHere())
                        return false;
                    Entity parent = addParts ? m_HierarchyPanel.GetSelected() : Entity {};
                    if (!addParts && m_EditingPrefab)
                        parent = m_ActiveScene->GetEntityByUUID(m_EditingPrefab->Root);
                    m_History.Record(*m_ActiveScene);
                    auto placed = figure.Place(*m_ActiveScene, parent, addParts);
                    if (!placed)
                        return false;
                    m_History.Record(*m_ActiveScene);
                    m_HierarchyPanel.SetSelected(placed);
                    return true;
                };
                m_SpriteEditor.Open(std::move(document));
            }
        }
    }

    template<typename Panel>
    void EditorLayer::OpenPanelDocument(Panel& panel, const std::string& id, const std::filesystem::path& file)
    {
        if (SameEditorSource(panel.GetFile(), file))
            return m_Panels.Open(id);
        ConfirmDocuments("opening " + file.filename().u8string(), [this, &panel, id, file] {
            if (panel.Open(file, true))
            {
                ShowSourceDraft(file);
                m_Panels.Open(id);
            }
            else
                Record(AssetError {AssetErrorCode::InvalidData, panel.GetStatus()});
        }, id);
    }

    static std::string PrefabUndoLabel(Scene& scene, const std::string& command, const nlohmann::json& args)
    {
        const bool  batch = command == "batch";
        const auto& step  = batch ? args.at("steps").at(0) : args;
        const auto  op    = batch ? step.at("op").get<std::string>() : command;
        const auto  id    = step.value("target", step.at("entity").get<std::string>());
        const auto  name  = EntityLabel(ResolveToolEntity(scene, id));
        if (op == "prefab_create")
            return "Create Prefab " + name;
        if (op == "prefab_unpack")
            return "Unpack " + name;
        if (op == "delete")
            return "Revert addition of " + name;
        if (batch && args.at("steps").size() > 1)
            return op == "prefab_apply" ? "Apply prefab changes" : "Revert prefab changes";
        auto field = PrefabFieldLabel(step.value("field", ""));
        if (field.empty())
            field = step.contains("addition") ? "added object" : "changes";
        return op == "prefab_apply" ? "Apply " + field + " to " + name : "Revert " + field + " of " + name;
    }

    void EditorLayer::BindPrefabCommands()
    {
        m_HierarchyPanel.PrefabCommand = [this](const std::string& op, const nlohmann::json& args) {
            auto* scene = m_HierarchyPanel.GetScene();
            try
            {
                if (!scene || m_Play.IsActive())
                    throw std::invalid_argument("Stop Play before editing a prefab.");
                m_AssetTools.Imports = m_AssetImports.get();
                // An open prefab with unsaved changes refuses to have its file replaced.
                if (!m_AssetTools.Panel)
                    m_AssetTools.Panel = [this](const std::filesystem::path& file, bool editing) {
                        return SourcePanel(file, editing);
                    };
                const auto registry = m_Assets ? m_Assets->GetRegistry() : nullptr;
                SceneOperations::Apply(*scene,
                                       m_History,
                                       op,
                                       args,
                                       OperationAccess::Edit,
                                       {},
                                       {},
                                       &m_AssetTools,
                                       PrefabUndoLabel(*scene, op, args));
                if (m_Assets && registry != m_Assets->GetRegistry())
                    Record(RefreshProductAssets());
                return true;
            }
            catch (const std::exception& error)
            {
                Record(AssetError {AssetErrorCode::InvalidArgument, error.what()});
                return false;
            }
        };
        m_HierarchyPanel.OpenPrefab = [this](Entity instance) { OpenPrefab(instance); };
        m_HierarchyPanel.ShowPrefab = [this](AssetID asset) {
            m_Panels.Open(PanelID::ContentBrowser);
            m_ContentBrowserPanel.Reveal(SourceFileOf(asset));
        };
        m_HierarchyPanel.CreatePrefab = [this](Entity entity) {
            m_Panels.Open(PanelID::ContentBrowser);
            m_ContentBrowserPanel.CreatePrefab(entity.GetUUID(), m_ContentBrowserPanel.GetCurrentFolder());
        };
        m_ContentBrowserPanel.PrefabSelection = [this](uint64_t id, const std::filesystem::path& target) {
            ContentBrowserPanel::PrefabRequest request;
            auto*                              scene = m_HierarchyPanel.GetScene();
            if (!scene || m_HierarchyPanel.SelectionSize() > 1)
                return request;
            auto item = id ? scene->GetEntityByUUID(id) : m_HierarchyPanel.GetSelected();
            if (!item)
                return request;
            request.Object = item.GetUUID();
            request.Name   = item.GetComponent<TagComponent>().Tag;
            request.Linked = item.HasComponent<PrefabInstanceComponent>();
            if (!target.empty())
            {
                auto count = [&](auto&& self, Entity entity) -> void {
                    if (entity.HasComponent<PrefabInstanceComponent>() &&
                        SourceFileOf(entity.GetComponent<PrefabInstanceComponent>().Prefab) == target)
                        ++request.Followers;
                    for (auto child : scene->GetChildren(entity))
                        self(self, child);
                };
                for (auto root : scene->GetRootEntities())
                    count(count, root);
            }
            return request;
        };
        m_ContentBrowserPanel.SavePrefab =
            [this](uint64_t id, const std::filesystem::path& file, bool nested, bool replace) {
                auto path = file.lexically_relative(m_AssetImports->GetConfig().RootDirectory);
                return m_HierarchyPanel.PrefabCommand("prefab_create",
                                                      {{"entity", std::to_string(id)},
                                                       {"path", path.generic_u8string()},
                                                       {"nested", nested},
                                                       {"replace", replace}});
            };
    }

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
        if (auto error = ProjectVersionProblem(file))
            return error->Message;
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
        Application::Get().GetWindow().SetTitle(EditorWindowTitle(file.Name));
        if (!OffscreenSession::Current)
        {
            RecentProjects recent(RecentProjects::DefaultStorageFile());
            recent.Touch(m_ProjectFile, file.Name, static_cast<int64_t>(std::time(nullptr)));
            std::string warning;
            if (auto error = recent.Save(&warning))
                CORE_WARN("Cannot save recent projects: {}", error->Message);
            else if (!warning.empty())
                CORE_WARN("{}", warning);
        }
        m_Preferences.Load();
        m_OpeningProject = std::async(std::launch::async, [this, config] {
            WorkCancellation   cancel(m_CancelScan);
            ProjectOpenOptions options;
            options.ScanProgress = &m_ScanProgress;
            return Project::OpenFiles(config, options);
        });
        return std::nullopt;
    }

    std::optional<std::string> EditorLayer::CheckProjectPlugins()
    {
        auto        opened = m_OpeningProject.get();
        if (const auto* error = std::get_if<AssetError>(&opened))
        {
            CORE_ERROR("Cannot open project: {}", error->Message);
            return "Cannot open the project: " + error->Message;
        }
        m_StartingProject = std::move(std::get<Scope<Project>>(opened));
        auto names        = PluginPermission::Names(m_StartingProject->GetPlugins());
        if (!names.empty())
        {
            if (const auto answer = PluginPermission(m_ProjectFile).Read())
                m_AllowProjectBinaries = *answer;
            else if (!OffscreenSession::Current)
                m_PluginNames = std::move(names);
        }
        return std::nullopt;
    }

    std::optional<std::string> EditorLayer::FinishOpeningProject()
    {
        const auto&        config  = m_ProjectConfig;
        auto               project = std::move(m_StartingProject);
        ProjectOpenOptions pluginOptions;
        pluginOptions.AllowProjectBinaries = m_AllowProjectBinaries;
        pluginOptions.Editor        = true;
        pluginOptions.EditorModules = CompiledEditorPluginModules();
        project->StartPlugins(pluginOptions);
        m_StartupDiagnostic = project->PluginStartupError();
        if (!m_StartupDiagnostic.empty() && OffscreenSession::Current)
            return m_StartupDiagnostic;
        if (m_Placements && !OffscreenSession::Current)
        {
            m_Autosave = CreateScope<Autosave>(config.RootDirectory);
            m_Recovery = m_Autosave->BeginSession();
            m_StartupRecovery = !m_Recovery.empty();
        }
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
        if (!project->GetRecoveryNotice().empty())
            m_SceneFileError = project->GetRecoveryNotice();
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
        m_AssetImports->HasPictureDraft = [this, panel = m_AssetImports->HasPictureDraft](SourceAssetID id) {
            if (panel && panel(id))
                return true;
            for (auto* tab : m_SpriteEditor.FileDocuments<AssetEditorDocument>())
                if (auto* doc = dynamic_cast<SpriteDocument*>(tab); doc && doc->Source() == id && doc->IsDirty())
                    return true;
            return false;
        };
        m_MaterialEditor.Bind(m_AssetImports.get());
        m_PropertiesPanel.SetImportService(m_AssetImports.get());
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
        m_ProjectSettingsPanel.ExportChanged = [this](const ProjectFile& settings) {
            m_ProjectConfig.ScriptFolders = MakeProjectConfig(m_ProjectFile.parent_path(), settings).ScriptFolders;
            if (m_AssetImports)
            {
                m_AssetImports->SetScriptFolders(m_ProjectConfig.ScriptFolders);
                Record(m_SceneAssetImports.Rematch(*m_AssetImports));
                Record(RefreshProductAssets());
            }
        };
        m_ProjectSettingsPanel.SetAudio(AudioSystem::Get(), m_Assets.get());
        // The Audio page applies to the engine itself; the config follows so hot reloads keep its choices.
        m_ProjectSettingsPanel.SetAudioChangedCallback([this](const AudioSpatialEditing::ProjectAudioValues& audio) {
            m_ProjectConfig.AudioHRTF                = audio.HRTF;
            m_ProjectConfig.DefaultAudioSpatializer  = audio.DefaultSpatializer;
            m_ProjectConfig.DefaultAudioOcclusion    = audio.DefaultOcclusion;
            m_ProjectConfig.MaxOcclusionRaysPerFrame = audio.MaxOcclusionRaysPerFrame;
            m_ProjectConfig.OcclusionStaleFrames     = audio.OcclusionStaleFrames;
        });
        m_PluginsPanel.Bind(m_ProjectFile, &m_AssetImports->GetPluginHost());
        m_UIDesigner.Bind(m_AssetImports.get());
        ComponentEditors::SetMotionPresetDirectories(SecondaryMotionEditing::BuiltInPresetDirectory(),
                                                     SecondaryMotionEditing::ProjectPresetDirectory(config.RootDirectory));
        BindScriptActions();
        m_ContentBrowserPanel.CreatedAnimation = [this](const auto& file) {
            m_SceneAssetImports.Request({file});
            OpenSprite(file);
        };
        m_ContentBrowserPanel.OpenSprite =
            m_PropertiesPanel.OpenSprite = [this](const auto& file) { OpenSprite(file); };
        m_ContentBrowserPanel.SetOpenFileCallback([this](const std::filesystem::path& path) {
            if (path.extension() == ".cs") return OpenScript(path);
            if (path.extension() == ".kans")
                ConfirmDiscard("opening " + path.filename().u8string(), [this, path] { Record(OpenScene(path)); });
            else if (path.extension() == ".timeline")
                m_TimelinePanel.OpenFile(path);
            else if (path.extension() == ".prefab")
                OpenPrefab(path);
            else if (path.extension() == ".material")
                OpenMaterial(path);
            else if (path.extension() == ".matparams")
                OpenPanelDocument(m_MaterialParameterCollectionPanel, PanelID::MaterialParameterCollections, path);
            else if (path.extension() == ".rendertexture")
                OpenPanelDocument(m_RenderTexturePanel, PanelID::RenderTexture, path);
            else if (path.extension() == ".physmat")
                OpenPhysicsMaterial(path);
            else if (path.extension() == ".audiobus")
            {
                if (m_AudioMixerPanel.Open(path))
                {
                    ShowSourceDraft(path);
                    m_Panels.Open(PanelID::AudioMixer);
                }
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
                OpenPanelDocument(m_MusicSetPanel, PanelID::MusicSet, path);
            else if (path.extension() == ".retarget")
                OpenRetarget(path);
            else if (path.extension() == ".volume")
                OpenVolumeProfile(path);
            else if (path.extension() == ".audioattenuation")
                OpenPanelDocument(m_AudioAttenuationPanel, PanelID::AudioAttenuation, path);
            else if (path.extension() == ".action")
                OpenPanelDocument(m_ActionMarkersPanel, PanelID::ActionMarkers, path);
            else if (path.extension() == ".vfxmodule")
                OpenVfxModule(path);
            else if (path.extension() == ".vfxsystem" || path.extension() == ".vfxemitter")
                OpenVfxSystem(path);
            else if (path.extension() == ".cloth")
                OpenClothFile(path);
            else if (path.extension() == ".ragdoll")
                OpenRagdollFile(path, m_HierarchyPanel.GetSelected());
            else if (path.extension() == ".kstrings")
            {
                m_UIDesigner.OpenTable(path);
                ShowSourceDraft(path);
            }
            else if (path.extension() == ".kuistyle")
            {
                m_UIDesigner.OpenStyle(path);
                ShowSourceDraft(path);
            }
            else if (path.extension() == ".kui")
                OpenUIAsset(path);
            else if (path.extension() == ".spriteanim" || path.extension() == ".katlas" ||
                     m_ContentBrowserPanel.HasSprites(path))
                OpenSprite(path);
            else
                OpenImporter(path);
        });
        // Its Refresh rescans the sources, then refreshes the published products.
        m_ContentBrowserPanel.SetMovedCallback([this](const auto& from, const auto& to) { FileMoved(from, to); });
        m_ContentBrowserPanel.SetRefreshProductsCallback([this] { Record(RefreshProductAssets()); });
        AddNewAssets();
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
                // Opening the tree is a request. Leaving it expanded after Cancel is not.
                if (!SameEditorSource(m_VolumePath, path) && ImGui::IsItemToggledOpen())
                    OpenVolumeProfile(path, true);
                if (SameEditorSource(m_VolumePath, path))
                    DrawVolumeProfile(true);
                else if (ImGui::SmallButton("Edit this profile"))
                    OpenVolumeProfile(path, true);
                ImGui::TreePop();
            }
        };
        m_ContentBrowserPanel.SetCreateMusicSetFromClipsCallback(
            [this](const std::vector<std::filesystem::path>& files) {
                if (!files.empty())
                    CreateMusicSet(files.front().parent_path(), files);
            });
        m_ContentBrowserPanel.SetCreateAudioEventFromClipsCallback(
            [this](const std::vector<std::filesystem::path>& files) { CreateAudioEventFromClips(files); });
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
        start(m_MaterialEditor.Window(), ".material", [this] { m_ContentBrowserPanel.CreateHere(".material"); });
        start(m_UIDesigner.Tables(), ".kstrings", [this] { m_ContentBrowserPanel.CreateHere(".kstrings"); });
        start(m_UIDesigner.Styles(), ".kuistyle", [this] { m_ContentBrowserPanel.CreateHere(".kuistyle"); });
        start(m_UIDesigner.Window(), ".kui", [this] { m_ContentBrowserPanel.CreateHere(".kui"); });
        start(m_VfxModules.Window(), ".vfxmodule", [this] { m_VfxModuleCreate.Open(m_ContentBrowserPanel.GetCurrentFolder()); });
        start(m_VfxSystems.Window(), ".vfxsystem", [this] { m_VfxSystemCreate.OpenSystem(m_ContentBrowserPanel.GetCurrentFolder()); });
        start(m_Controllers.Window(), ".animcontroller", [this] { m_ContentBrowserPanel.CreateHere(".animcontroller"); });
        start(m_Ragdolls.Window(), ".ragdoll", {});
        start(m_AudioEvents.Window(), ".audioevent", [this] { m_ContentBrowserPanel.CreateHere(".audioevent"); });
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
        BindPrefabCommands();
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
                if (!m_ActiveScene || PlayingHere())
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
            if (parent && file.extension() == ".material" && parent.HasComponent<SpriteRendererComponent>())
            {
                const auto material = FindAsset(file, AssetType::Material);
                if (material.IsValid())
                    parent.PatchComponent<SpriteRendererComponent>([&](auto& sprite) { sprite.Material = material; });
                else
                    Record(AssetError {AssetErrorCode::InvalidArgument,
                                       file.filename().u8string() + " is not a project material."});
            }
            else if (file.extension() == ".cs")
                DropScript(file, parent);
            else
                DropAssets(file, parent);
        });
        CORE_INFO("Opened project '{}'", m_AssetImports->GetConfig().Name);
        StartProjectImports();
        return std::nullopt;
    }

    struct EditorLayer::PreparedAssets
    {
        Ref<const AssetRegistry> Registry;
        std::vector<EditorAssetChoice> Choices, Files;
        ContentBrowserPanel::StartupSources Browser;
        Scope<SceneAssetImportQueue::StartupIndex> SceneSources;
        std::unordered_map<SourceAssetID, AssetPath> Models;
        AssetManager::ScriptPaths Scripts;
        std::vector<std::filesystem::path> Folders;
        std::map<AssetID, std::string> MissingSprites;
        std::vector<AssetError> Errors;

        void Index(const ProjectConfig& config, const std::vector<SourceAssetMetadata>& sources)
        {
            Folders = config.ScriptFolders;
            ScriptPathIndex index(config);
            std::unordered_map<SourceAssetID, const SourceAssetMetadata*> indexed;
            for (const auto& source : sources)
            {
                if (source.Exists)
                    indexed.emplace(source.sourceAssetID, &source);
                if (!Folders.empty())
                    index.AddScene(source, Scripts);
                if (source.SpriteRecords.empty())
                    continue;
                auto records = ReadSpriteRecords(source.SpriteRecords);
                if (auto* rows = std::get_if<std::vector<SpriteRegion>>(&records))
                {
                    for (const auto& row : *rows)
                        if (row.Removed)
                            MissingSprites.emplace(AssetID(source.sourceAssetID, row.Local), row.Name);
                }
                else
                    Errors.push_back(std::get<AssetError>(records));
            }
            Registry->ForEachProduct(EditorAssetTarget, [&](const ProductRecord& product) {
                auto id    = product.Metadata.assetID;
                auto found = indexed.find(id.GetSourceID());
                if (found == indexed.end())
                    return;
                if (product.Metadata.Type == AssetType::Model || product.Metadata.Type == AssetType::Prefab)
                    Models.emplace(id.GetSourceID(), found->second->Path);
                if (!Folders.empty())
                {
                    auto path = index.Path(*found->second, product.Metadata);
                    if (!path.empty())
                        Scripts.emplace(id, std::move(path));
                }
            });
        }
    };

    void EditorLayer::StartProjectImports()
    {
        // An edit during viewport setup must be compared to the pre-import revision.
        if (!m_DeferProjectImports && !OffscreenSession::Current)
            m_AssetFolder.Open(m_AssetImports->GetConfig().AssetDirectory);
        if (m_WaitForScene)
        {
            m_DeferProjectImports = true;
            return;
        }
        m_DeferProjectImports = false;
        // Capture only private output. The owner consumes it after the worker future joins.
        m_StartupProducts = CreateRef<PreparedAssets>();
        m_AssetImports->PrepareStartupAssets = [output = m_StartupProducts](Project& project) {
            auto sources = project.GetSourceAssetDatabase().GetAllSources();
            auto current = project.GetRuntimeAssetRegistry();
            output->Choices = BuildAssetChoices(project, *current, sources, &output->Files);
            output->Registry = current;
            output->Index(project.GetConfig(), sources);
            output->Browser = ContentBrowserPanel::PrepareSources(project, *current, sources, output->Choices);
            output->SceneSources = CreateScope<SceneAssetImportQueue::StartupIndex>(*current, sources);
        };
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        Record(m_SceneAssetImports.StartStartupSweep(*m_AssetImports, options, m_Preferences.Get().AutoImportAssets));
        m_AssetImports->PrepareStartupAssets = {};
        m_SceneAssetImports.CollectProject(*m_AssetImports);
    }

    std::variant<std::monostate, AssetError> EditorLayer::RefreshProductAssets(Ref<const AssetRegistry> snapshot,
                                                                               Ref<PreparedAssets> prepared)
    {
        KANS_PROFILE_SCOPE("Refresh editor product assets");
        if (!m_AssetImports || !m_Viewport)
            return AssetError {AssetErrorCode::NotFound, "Project/scene renderer is unavailable"};
        if (!snapshot)
            snapshot = m_AssetImports->GetRuntimeAssetRegistry();
        if (!prepared || prepared->Registry != snapshot || prepared->Folders != m_ProjectConfig.ScriptFolders)
        {
            prepared = CreateRef<PreparedAssets>();
            prepared->Registry = snapshot;
            prepared->Choices  = BuildAssetChoices(*m_AssetImports, *snapshot, &prepared->Files);
            prepared->Index(m_ProjectConfig, m_AssetImports->GetKnownSources());
        }
        auto& pickers = AssetChoiceImport::Get();
        AssetChoiceList choices(std::move(prepared->Choices));
        pickers.Files = std::move(prepared->Files);
        pickers.Missing.clear();
        for (const auto& choice : choices)
            if (!choice.Imported)
                pickers.Missing.emplace(choice.ID, choice.SourcePath);
        for (auto* tab : m_SpriteEditor.FileDocuments<AssetEditorDocument>())
            if (auto* doc = dynamic_cast<SpriteDocument*>(tab))
                doc->Refresh();
        if (prepared->SceneSources)
        {
            m_ContentBrowserPanel.ApplySources(std::move(prepared->Browser), snapshot);
            m_SceneAssetImports.PrepareRematch(std::move(prepared->SceneSources));
        }
        else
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
        m_SceneSettingsPanel.InvalidateEnvironmentMaps();
        auto indexModels = [&] {
            for (const auto& error : prepared->Errors)
                Record(error);
            m_PropertiesPanel.MissingSprites = std::move(prepared->MissingSprites);
            m_Assets->IndexModels(prepared->Models);
            m_Assets->IndexPaths(std::move(prepared->Scripts));
        };
        if (m_Assets)
        {
            auto changed = m_Assets->SetRegistry(std::move(snapshot));
            if (const auto* error = std::get_if<AssetError>(&changed))
                return *error;
            indexModels();
            const auto& products = std::get<ProductChangeSet>(changed);
            RefreshVfxEditors(&products);
            m_MaterialThumbnails->Publish(*m_Assets->GetRegistry(), m_PropertiesPanel.AssetChoices(), EditorAssetTarget);
            if (m_VfxThumbnails)
                m_VfxThumbnails->Retry();
            AudioSystem::ReloadProjectBusLayout(m_ProjectConfig, *m_Assets, products);
            if (m_ActiveScene && !PlayingHere() && (!products.Added.empty() || !products.Modified.empty()))
                m_ActiveScene->BeginLoad({}, false);
            return std::monostate {};
        }
        auto provider = LooseFileAssetProvider::Open(m_AssetImports->GetProductDirectory());
        if (const auto* error = std::get_if<AssetError>(&provider))
            return *error;
        AssetManagerSpecification spec;
        spec.ProductDamaged = m_AssetImports->RepairOnDamage();
        spec.Target = EditorAssetTarget;
        if (!OffscreenSession::Current && AsyncSceneOpenEnabled())
            spec.WorkerCount = 4;
        m_Assets    = CreateScope<AssetManager>(
            std::get<Ref<LooseFileAssetProvider>>(std::move(provider)), std::move(snapshot), std::move(spec));
        indexModels();
        RefreshVfxEditors();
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
            },
            [assets = m_Assets.get()](AssetID id) -> Ref<const UIStyle> {
                auto s = assets->Request<UIStyle>(id);
                return s.IsReady() ? s.Asset : Ref<const UIStyle>();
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

    std::vector<AssetID> EditorLayer::AudioClipsOf(const std::vector<std::filesystem::path>& files)
    {
        std::vector<AssetID> clips;
        for (const auto& file : files)
            for (const auto& choice : m_Controllers.Choices)
                if (choice.Type == AssetType::AudioClip && CanonicalFile(choice.SourcePath) == CanonicalFile(file))
                {
                    AssetChoiceImport::Get().Use(choice);
                    clips.push_back(choice.ID);
                    break;
                }
        return clips;
    }

    void EditorLayer::CreateAudioEventFromClips(const std::vector<std::filesystem::path>& files)
    {
        if (!m_AssetImports || files.empty())
            return;
        const auto clips = AudioClipsOf(files);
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

    void EditorLayer::AddNewAssets()
    {
        using Folder = const std::filesystem::path&;
        using Stem   = const std::string&;
        using File   = std::variant<std::filesystem::path, AssetError>;
        auto& assets = m_ContentBrowserPanel.NewAssets;
        assets.clear();
        // The written file is imported and opened the way a double-click opens it.
        const auto add = [&](const char*                       icon,
                             const char*                       label,
                             const char*                       stem,
                             const char*                       extension,
                             std::function<File(Folder, Stem)> write,
                             bool                              open = true) -> ContentBrowserPanel::NewAsset& {
            assets.push_back({icon, label, stem, extension, [this, open, write = std::move(write)](Folder folder, Stem name) {
                                  const auto written = write(folder, name);
                                  if (const auto* error = std::get_if<AssetError>(&written))
                                      return error->Message;
                                  const auto& file = std::get<std::filesystem::path>(written);
                                  m_SceneAssetImports.Request({file});
                                  if (open)
                                      m_ContentBrowserPanel.OpenSource(file);
                                  return std::string();
                              }});
            return assets.back();
        };
        const auto writeText = [](Folder folder, Stem stem, const char* extension, const std::string& text) -> File {
            const auto file = folder / std::filesystem::u8path(stem + extension);
            if (auto failure = WriteEditorSource(file, text, false))
                return *failure;
            return file;
        };
        const auto writeSource = [writeText](Folder                                      folder,
                                             Stem                                        stem,
                                             const char*                                 extension,
                                             const std::variant<std::string, AssetError>& text) -> File {
            if (const auto* error = std::get_if<AssetError>(&text))
                return *error;
            return writeText(folder, stem, extension, std::get<std::string>(text));
        };

        add(ICON_FA_IMAGE, "Render Texture", "NewRenderTexture", ".rendertexture", [](Folder folder, Stem stem) -> File {
            return VideoEditing::CreateRenderTextureFile(folder, stem, {});
        });
        assets.push_back({ICON_FA_CODE, "C# Script", "NewScript", ".cs", m_CreateScriptFile});
        add(ICON_FA_CODE, "Surface Shader", "NewSurface", ".shaderprog", CreateSurfaceShader, false);
        assets.push_back({ICON_FA_PALETTE, "Material", "NewMaterial", ".material", [this](Folder folder, Stem stem) {
                              std::filesystem::path file;
                              const auto error = m_MaterialEditor.Create(folder, stem, &file);
                              if (!error)
                                  m_SceneAssetImports.Request({file});
                              return error.value_or("");
                          }});
        add(ICON_FA_SLIDERS, "Material Parameter Collection", "NewMaterialParameters", ".matparams",
            [writeSource](Folder folder, Stem stem) {
                return writeSource(folder, stem, ".matparams", SerializeMaterialParameterCollection({stem, {}}));
            });
        add(ICON_FA_IMAGE, "Tile Set", "NewTiles", ".tileset", [writeText](Folder folder, Stem stem) {
            return writeText(folder, stem, ".tileset", TileSet().Encode());
        });
        add(ICON_FA_IMAGE, "Sprite Animation", "NewAnimation", ".spriteanim", [writeText](Folder folder, Stem stem) {
            return writeText(folder, stem, ".spriteanim", SpriteAnimation().Encode());
        });
        add(ICON_FA_IMAGE, "Sprite Atlas", "NewAtlas", ".katlas", [writeSource](Folder folder, Stem stem) {
            return writeSource(folder, stem, ".katlas", WriteSpriteAtlas({}));
        });
        add(ICON_FA_LIST, "String Table", "NewStringTable", ".kstrings", [writeSource](Folder folder, Stem stem) {
            return writeSource(folder, stem, ".kstrings", SerializeStringTable({"en", {"en"}, {}}));
        });
        add(ICON_FA_PAINTBRUSH, "UI Style", "NewUIStyle", ".kuistyle", [writeSource](Folder folder, Stem stem) {
            YAML::Node source;
            source["WidgetTypes"].push_back("Button");
            source["States"]["Normal"] = YAML::Node(YAML::NodeType::Map);
            return writeSource(folder, stem, ".kuistyle", SerializeUIStyle(source));
        });
        add(ICON_FA_DESKTOP, "UI", "NewUI", ".kui", [writeSource](Folder folder, Stem stem) {
            UIData data; // A screen at 1920 x 1080 that scales with the window.
            data.ScaleMode = UIScaleMode::ScaleWithScreenSize;
            return writeSource(folder, stem, ".kui", SerializeUISource(data));
        });
        add(ICON_FA_FILM, "Timeline", "NewTimeline", ".timeline", [writeText](Folder folder, Stem stem) {
            TimelineData data;
            data.Length = 5;
            YAML::Emitter out;
            out << EncodeTimelineNode(data);
            return writeText(folder, stem, ".timeline", out.c_str() + std::string("\n"));
        });
        assets.push_back({ICON_FA_LAYER_GROUP, "Audio Event", "NewAudioEvent", ".audioevent", [this](Folder folder, Stem stem) {
                              m_AudioEvents.OpenNew(folder, stem); // An event needs a clip: its first Save writes the file.
                              return std::string();
                          }});
        assets.push_back({ICON_FA_PERSON_RUNNING, "Animation Controller", "NewAnimationController", ".animcontroller",
                          [this](Folder folder, Stem stem) {
                              auto        created = m_Controllers.Create(folder, {}, {}, stem);
                              const auto* error   = std::get_if<AssetError>(&created);
                              return error ? error->Message : std::string();
                          }});
        auto& action = add(ICON_FA_BOLT, "Action", "NewAction", ".action", [this, writeText](Folder folder, Stem stem) {
            ActionData data;
            data.Clip = m_NewActionClip;
            return writeText(folder, stem, ".action", ActionMarkerEditing::ToText(data));
        });
        action.Choose = [this](std::string& stem) {
            ImGui::TextDisabled("The clip the action plays");
            Picker::Filter("Search clips");
            bool chosen = false;
            for (const auto& choice : m_Controllers.Choices)
                if (choice.Type == AssetType::AnimationClip && Picker::Matches(choice.Name) && AssetChoiceRow(choice, false))
                {
                    AssetChoiceImport::Get().Use(choice);
                    m_NewActionClip = choice.ID;
                    // "Hero.fbx / Run" names the action Run.
                    const auto part = choice.Name.find_last_of("/\\");
                    auto       name = std::filesystem::u8path(choice.Name.substr(part == std::string::npos ? 0 : part + 1))
                                    .stem()
                                    .u8string();
                    name.erase(0, name.find_first_not_of(' '));
                    if (Browser::ValidName(name))
                        stem = name;
                    chosen = true;
                }
            AssetFileRows(AssetType::AnimationClip, Picker::Matches);
            return chosen;
        };
        add(ICON_FA_BONE, "Retarget Profile", "NewRetargetProfile", ".retarget", [writeText](Folder folder, Stem stem) {
            return writeText(folder, stem, ".retarget", SerializeRetargetProfile({}));
        });
        add(ICON_FA_CUBE, "Volume Profile", "NewVolume", ".volume", [](Folder folder, Stem stem) -> File {
            auto file = ComponentEditors::NewVolumeProfileFile(folder, stem);
            if (file.empty())
                return AssetError {AssetErrorCode::IoError, "Cannot write " + stem + ".volume"};
            return file;
        });
        add(ICON_FA_CHART_LINE, "Audio Attenuation", "NewAudioAttenuation", ".audioattenuation", [](Folder folder, Stem stem) {
            return AudioAttenuationEditing::CreateAttenuationFile(folder, stem);
        });
        add(ICON_FA_MUSIC, "Music Set", "NewMusicSet", ".musicset", [](Folder folder, Stem stem) {
            return MusicSetEditing::CreateMusicSetFile(folder, stem);
        });
        add(ICON_FA_ATOM, "Physics Material", "NewPhysicsMaterial", ".physmat", [](Folder folder, Stem stem) {
            return PhysicsEditing::CreatePhysicsMaterialFile(folder, stem);
        });
        // These ask for a template too, with the name, before they write the file.
        const auto dialog = [&](const char* icon, const char* label, const char* extension, std::function<void(Folder)> open) {
            assets.push_back({icon, label, {}, extension, {}, {}, std::move(open)});
        };
        dialog(ICON_FA_WAND_MAGIC_SPARKLES, "VFX System", ".vfxsystem", [this](Folder folder) {
            m_VfxSystemCreate.OpenSystem(folder);
        });
        dialog(ICON_FA_WAND_MAGIC_SPARKLES, "VFX Emitter", ".vfxemitter", [this](Folder folder) {
            m_VfxSystemCreate.OpenEmitter(folder, [this] { return ProjectVfxAssets(AssetType::VfxEmitter); });
        });
        dialog(ICON_FA_DIAGRAM_PROJECT, "VFX Module", ".vfxmodule", [this](Folder folder) { m_VfxModuleCreate.Open(folder); });
    }

    void EditorLayer::FileMoved(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        if (m_Autosave)
            m_Autosave->FileMoved(from, to);
        auto&                            drafts = m_AssetTools.Documents;
        decltype(m_AssetTools.Documents) moved;
        for (auto& [path, doc] : drafts)
            moved.emplace(Browser::FollowMove(path, from, to).value_or(path), std::move(doc));
        drafts = std::move(moved);
        for (auto* window : AssetEditors())
            window->FileMoved(from, to);
        const auto follow = [&](auto& panel) {
            if (const auto file = Browser::FollowMove(panel.GetFile(), from, to))
                panel.SetFile(*file);
        };
        follow(m_ActionMarkersPanel);
        follow(m_AudioAttenuationPanel);
        follow(m_AudioMixerPanel);
        m_MaterialParameterCollectionPanel.FileMoved(from, to);
        m_MaterialEditor.MoveDrafts(from, to);
        follow(m_MusicSetPanel);
        follow(m_PhysicsMaterialPanel);
        follow(m_RenderTexturePanel);
        follow(m_ViewportPanel.GetClothPaint().Session());
        m_TimelinePanel.FileMoved(from, to);
        for (auto* path : {&m_Retarget.Path, &m_VolumePath, &m_ScenePath})
            if (const auto file = Browser::FollowMove(*path, from, to))
                *path = *file;
    }

    void EditorLayer::OpenRetarget(const std::filesystem::path& path)
    {
        if (SameEditorSource(m_Retarget.Path, path))
            return m_Panels.Open(PanelID::Retarget);
        ConfirmDocuments("opening " + path.filename().u8string(), [this, path] {
            if (LoadRetarget(path))
            {
                ShowSourceDraft(path);
                m_Panels.Open(PanelID::Retarget);
            }
        }, PanelID::Retarget);
    }

    bool EditorLayer::LoadRetarget(const std::filesystem::path& path)
    {
        std::ifstream file(path);
        if (!file)
        {
            Record(AssetError {AssetErrorCode::IoError, "Cannot read " + path.filename().u8string()});
            return false;
        }
        auto data = ParseRetargetProfile(std::string(std::istreambuf_iterator<char>(file), {}));
        if (auto* error = std::get_if<AssetError>(&data))
        {
            Record(*error);
            return false;
        }
        m_Retarget         = {};
        m_Retarget.Path    = path;
        m_Retarget.Profile = std::get<RetargetProfileData>(std::move(data));
        m_SavedRetarget    = m_Retarget.Profile;
        return true;
    }

    bool EditorLayer::IsRetargetDirty() const
    {
        if (m_Retarget.Path.empty())
            return false;
        if (!m_SavedRetarget)
            return true;
        const auto sameRig = [](const RetargetRig& a, const RetargetRig& b) {
            return a.Skeleton == b.Skeleton && a.Root == b.Root && a.Pelvis == b.Pelvis &&
                   std::equal(a.Chains.begin(),
                              a.Chains.end(),
                              b.Chains.begin(),
                              b.Chains.end(),
                              [](const RetargetChain& x, const RetargetChain& y) {
                                  return x.Name == y.Name && x.Start == y.Start && x.End == y.End;
                              });
        };
        const auto& a = m_Retarget.Profile;
        const auto& b = *m_SavedRetarget;
        return !sameRig(a.Source, b.Source) || !sameRig(a.Target, b.Target) || a.Joints != b.Joints ||
               a.Pose != b.Pose || a.HeightRatio != b.HeightRatio || a.Scale != b.Scale ||
               !std::equal(a.Maps.begin(),
                           a.Maps.end(),
                           b.Maps.begin(),
                           b.Maps.end(),
                           [](const ChainMapping& x, const ChainMapping& y) {
                               return x.Source == y.Source && x.Target == y.Target && x.Mode == y.Mode &&
                                      x.IK == y.IK && x.Blend == y.Blend;
                           });
    }

    bool EditorLayer::SaveRetarget()
    {
        if (m_AssetImports && m_AssetImports->IsReadOnly(m_Retarget.Path))
        {
            m_Retarget.Status = "Plugin content is read-only.";
            Record(AssetError {AssetErrorCode::IoError, m_Retarget.Status});
            return false;
        }
        auto text = SerializeRetargetProfile(m_Retarget.Profile);
        auto validated = ParseRetargetProfile(text);
        if (const auto* error = std::get_if<AssetError>(&validated))
        {
            m_Retarget.Status = error->Message;
            Record(*error);
            return false;
        }
        if (auto error = SaveEditorSource(&m_AssetTools, m_Retarget.Path, text))
        {
            m_Retarget.Status = error->Message;
            Record(*error);
            return false;
        }
        m_SavedRetarget = m_Retarget.Profile;
        m_Retarget.Status = BuildSavedSource(m_AssetImports.get(), m_Retarget.Path);
        return true;
    }
    void EditorLayer::DrawRetarget()
    {
        if (m_Retarget.Path.empty())
            return;
        auto entity   = m_HierarchyPanel.GetSelected();
        auto contacts = entity && entity.HasComponent<AnimatorComponent>() ?
                            &entity.GetComponent<AnimatorComponent>().Retargets :
                            nullptr;
        DrawSourceHistory(m_Retarget.Path);
        m_Retarget.Draw(
            m_PropertiesPanel,
            [this](const auto& path) {
                if (path == m_Retarget.Path)
                {
                    if (!SaveRetarget())
                        return;
                }
                else
                    m_Retarget.Status = BuildSavedSource(m_AssetImports.get(), path);
                m_ContentBrowserPanel.Reveal(path);
            },
            contacts);
    }
    void EditorLayer::OpenVolumeProfile(const std::filesystem::path& file, bool inlineEdit)
    {
        if (SameEditorSource(m_VolumePath, file))
        {
            if (!inlineEdit)
                m_Panels.Open(PanelID::VolumeProfile);
            return;
        }
        ConfirmDocuments(
            "opening " + file.filename().u8string(),
            [this, file, inlineEdit] {
                if (LoadVolumeProfile(file))
                {
                    ShowSourceDraft(file);
                    if (!inlineEdit)
                        m_Panels.Open(PanelID::VolumeProfile);
                }
            },
            PanelID::VolumeProfile);
    }

    bool EditorLayer::LoadVolumeProfile(const std::filesystem::path& file)
    {
        std::ifstream input(file);
        if (!input)
        {
            Record(AssetError {AssetErrorCode::IoError, "Cannot read " + file.filename().u8string()});
            return false;
        }
        auto result = ParseVolumeProfile(std::string(std::istreambuf_iterator<char>(input), {}));
        if (auto* error = std::get_if<AssetError>(&result))
        {
            Record(*error);
            return false;
        }
        m_VolumeProfile = std::get<VolumeProfileData>(std::move(result));
        m_SavedVolume = m_VolumeProfile;
        m_VolumeRecovered = false;
        m_VolumePath = file;
        m_VolumeStatus.clear();
        return true;
    }

    bool EditorLayer::IsVolumeDirty() const
    {
        return !m_VolumePath.empty() && (m_VolumeRecovered || m_VolumeProfile.Overrides != m_SavedVolume.Overrides ||
                                         m_VolumeProfile.Unknown != m_SavedVolume.Unknown);
    }

    bool EditorLayer::SaveVolumeProfile()
    {
        if (m_AssetImports && m_AssetImports->IsReadOnly(m_VolumePath))
        {
            m_VolumeStatus = "Plugin content is read-only.";
            Record(AssetError {AssetErrorCode::IoError, m_VolumeStatus});
            return false;
        }
        auto data = m_VolumeProfile;
        data.Validate();
        if (auto error = SaveEditorSource(&m_AssetTools, m_VolumePath, SerializeVolumeProfile(data)))
        {
            m_VolumeStatus = error->Message;
            Record(*error);
            return false;
        }
        m_VolumeProfile = std::move(data);
        m_SavedVolume = m_VolumeProfile;
        m_VolumeRecovered = false;
        m_VolumeStatus = BuildSavedSource(m_AssetImports.get(), m_VolumePath);
        return true;
    }

    AssetID EditorLayer::CreateVolumeProfile(const std::filesystem::path& directory, bool inlineEdit)
    {
        if (!m_AssetImports)
            return {};
        // The picker must return the new field value during this frame. It cannot hold an
        // entity's component reference across a confirmation dialog.
        if (IsVolumeDirty())
        {
            m_VolumeStatus = "Save this profile before creating another one.";
            Record(AssetError {AssetErrorCode::InvalidArgument, m_VolumeStatus});
            m_Panels.Open(PanelID::VolumeProfile);
            return {};
        }
        if (m_AssetImports->IsReadOnly(directory))
        {
            Record(AssetError {AssetErrorCode::IoError, "Plugin content is read-only."});
            return {};
        }
        auto file = ComponentEditors::NewVolumeProfileFile(directory);
        if (file.empty())
        {
            Record(AssetError {AssetErrorCode::IoError, "Cannot create a volume profile in " + directory.u8string()});
            return {};
        }
        const auto source = FindSource(*m_AssetImports, file);
        if (const auto* error = std::get_if<AssetError>(&source))
        {
            Record(*error);
            return {};
        }
        OpenVolumeProfile(file, inlineEdit);
        if (!SameEditorSource(m_VolumePath, file))
            return {};
        m_VolumeStatus = BuildSavedSource(m_AssetImports.get(), file);
        m_ContentBrowserPanel.Reveal(file);
        return AssetID(std::get<SourceAssetMetadata>(source).sourceAssetID, 1);
    }

    void EditorLayer::DrawVolumeProfile(bool inlineEdit)
    {
        if (m_VolumePath.empty())
        {
            ImGui::TextDisabled("Open a volume profile");
            return;
        }
        DrawSourceHistory(m_VolumePath);
        ImGui::Text("%s%s", m_VolumePath.filename().u8string().c_str(), IsVolumeDirty() ? " *" : "");
        if (ImGui::Button("Save"))
            SaveVolumeProfile();
        ImGui::SameLine();
        ImGui::TextUnformatted(m_VolumeStatus.c_str());
        if (inlineEdit || PropertyGrid::BeginCard("VolumeProfile", ICON_FA_CUBE, "Volume Profile"))
            ComponentEditors::DrawVolumeProfile(m_VolumeProfile, m_PropertiesPanel);
        if (!inlineEdit)
            PropertyGrid::EndCard();
    }

    void EditorLayer::CreateMusicSet(const std::filesystem::path&              directory,
                                     const std::vector<std::filesystem::path>& clips)
    {
        MusicSetData data;
        std::string  stem = "NewMusicSet";
        if (!clips.empty())
        {
            const auto ids = AudioClipsOf(clips);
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
        OpenPanelDocument(m_MusicSetPanel, PanelID::MusicSet, file);
        m_ContentBrowserPanel.Reveal(file);
    }

    AssetID EditorLayer::FindPublishedModel(SourceAssetID source) const
    {
        for (const auto& record : m_AssetImports->GetRuntimeAssetRegistry()->GetAllProducts())
            if (record.Metadata.assetID.GetSourceID() == source &&
                (record.Metadata.Type == AssetType::Model || record.Metadata.Type == AssetType::Prefab) &&
                record.Target == EditorAssetTarget)
                return record.Metadata.assetID;
        return {};
    }

    std::optional<SourceAssetID> EditorLayer::FindModelSource(const std::filesystem::path& file, bool prefab)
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
                (std::get<RegisteredImporter>(selected).Name != "ModelImporter" &&
                 !(prefab && std::get<RegisteredImporter>(selected).Name == "PrefabImporter")))
                return std::nullopt;
            return source.sourceAssetID;
        }
        return std::nullopt;
    }

    void EditorLayer::CancelFileDrops()
    {
        if (!m_OutsideFiles.empty() || !m_FilePlacements.empty() || !m_Drops.empty() || !m_PendingAudio.empty() ||
            m_PendingPlacement)
            CORE_WARN("The scene closed before the file drop finished. Files already copied stay in the project.");
        m_OutsideFiles.clear();
        m_FilePlacements.clear();
    }

    void EditorLayer::DrawFileConflicts()
    {
        constexpr const char* title = "Files already exist##Browser";
        if (!m_OutsideFiles.empty() && !m_OutsideFiles.front().Conflicts.empty() && !ImGui::IsPopupOpen(title))
            ImGui::OpenPopup(title);
        if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (m_OutsideFiles.empty() || m_OutsideFiles.front().Conflicts.empty())
            ImGui::CloseCurrentPopup();
        else
        {
            auto& drop = m_OutsideFiles.front();
            ImGui::TextUnformatted("Replace matching files, keep both copies or skip these names?");
            ImGui::BeginChild("Names", {420, 120});
            for (const auto& path : drop.Conflicts)
                ImGui::TextUnformatted(path.filename().u8string().c_str());
            ImGui::EndChild();
            auto answer = [&](Browser::DropChoice choice) {
                drop.Choice = choice;
                drop.Conflicts.clear();
                ImGui::CloseCurrentPopup();
            };
            if (ImGui::Button("Replace"))
                answer(Browser::DropChoice::Replace);
            ImGui::SameLine();
            if (ImGui::Button("Keep both"))
                answer(Browser::DropChoice::KeepBoth);
            ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            if (ImGui::Button("Skip") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                answer(Browser::DropChoice::Skip);
        }
        ImGui::EndPopup();
    }

    void EditorLayer::ProcessFileDrops()
    {
        if (!m_AssetImports || !m_ActiveScene || (m_OutsideFiles.empty() && m_FilePlacements.empty()))
            return;
        auto snapshot = m_AssetImports->GetSnapshot();
        if (auto* failure = std::get_if<AssetError>(&snapshot))
            return Record(*failure);
        if (std::get<EditorAssetImportSnapshot>(snapshot).State == EditorAssetImportState::Building)
            return;
        if (!m_FilePlacements.empty() && !PlayingHere())
        {
            const auto& batch = m_FilePlacements.front();
            if (std::none_of(batch.Files.begin(), batch.Files.end(), [this](const auto& file) {
                    return m_SceneAssetImports.Requested(file);
                }))
            {
                PlaceImported(batch);
                m_FilePlacements.pop_front();
            }
        }
        if (m_OutsideFiles.empty() || !m_OutsideFiles.front().Conflicts.empty())
            return;
        auto& drop   = m_OutsideFiles.front();
        auto  result = m_ContentBrowserPanel.Operations().Drop(
            drop.Files, drop.Directory, drop.Scene, PlayingHere(), drop.Choice);
        if (const auto* failure = std::get_if<AssetError>(&result))
            Record(*failure);
        else
        {
            auto& files = std::get<Browser::FileDrop>(result);
            if (!files.Conflicts.empty())
            {
                drop.Conflicts = std::move(files.Conflicts);
                return;
            }
            if (!files.Unsupported.empty())
            {
                std::string message = "No importer for";
                for (const auto& extension : files.Unsupported)
                    message += " " + extension;
                Record(AssetError {AssetErrorCode::InvalidArgument, message});
            }
            if (!files.Selected.empty())
                m_ContentBrowserPanel.SelectDrop(drop.Directory, files.Selected);
            m_SceneAssetImports.Request(files.Imports);
            if (!files.Place.empty())
            {
                drop.Files = std::move(files.Place);
                m_FilePlacements.push_back(std::move(drop));
            }
        }
        m_OutsideFiles.pop_front();
    }

    AssetID EditorLayer::SingleSprite(AssetID texture) const
    {
        AssetID sprite;
        if (texture.IsValid())
            for (const auto& choice : m_PropertiesPanel.AssetChoices())
                if (choice.Type == AssetType::Sprite && choice.ID.GetSourceID() == texture.GetSourceID())
                {
                    if (sprite.IsValid())
                        return {};
                    sprite = choice.ID;
                }
        return sprite;
    }

    void EditorLayer::PlaceImported(const OutsideFiles& batch)
    {
        const auto parent = m_ActiveScene->GetEntityByUUID(batch.Parent || !m_EditingPrefab ? batch.Parent : m_EditingPrefab->Root);
        if (batch.Parent && !parent)
            return Record(AssetError {AssetErrorCode::NotFound, "The parent for the dropped files was deleted."});
        if (batch.Position && m_ViewportPanel.Is2D() && parent &&
            glm::determinant(m_ActiveScene->GetWorldTransform(parent)) == 0)
            return Record(AssetError {AssetErrorCode::InvalidArgument, "Cannot place under a parent with zero scale."});
        std::vector<DroppedAsset> assets;
        for (const auto& file : batch.Files)
        {
            if (!AcceptPrefab(file))
                continue;
            const auto  kind  = Browser::KindOf(file, false);
            const auto  type  = kind == Browser::AssetKind::Model ? AssetType::Model :
                                kind == Browser::AssetKind::Prefab ? AssetType::Prefab :
                                kind == Browser::AssetKind::Audio ? AssetType::AudioClip :
                                kind == Browser::AssetKind::Video ? AssetType::VideoClip :
                                                                    AssetType::Texture;
            const auto* build = m_AssetImports->LastBuild(file);
            const auto  id    = FindPublished(file, type);
            if (!id.IsValid() || (build && build->Failed))
            {
                Record(AssetError {AssetErrorCode::InvalidData,
                                   "Cannot place " + file.filename().u8string() +
                                       (build ? ": " + build->Status : ". Check the import in the Console.")});
                continue;
            }
            if (file.extension() == ".hdr")
            {
                PlaceAsset(file, parent, batch.Position);
                continue;
            }
            const auto sprite = type == AssetType::Texture ? SingleSprite(id) : AssetID {};
            assets.push_back(
                {sprite.IsValid() ? AssetType::Sprite : type, sprite.IsValid() ? sprite : id, file.stem().u8string()});
        }
        const auto placed = PlaceDroppedAssets(*m_ActiveScene,
                                               m_History,
                                               parent,
                                               batch.Position,
                                               assets,
                                               m_ViewportPanel.Is2D() && KansFileSystem::Sorting().PlaneXZ,
                                               [&](Entity e) {
                                                   if (batch.SpriteOrigin && Gizmo::CanTransform(*m_ActiveScene, e))
                                                   {
                                                       auto world = m_ActiveScene->GetWorldTransform(e);
                                                       world[3]   = glm::vec4(*batch.SpriteOrigin, 1);
                                                       m_ActiveScene->SetWorldTransform(e, world);
                                                       m_ViewportPanel.SnapPlaced(e, true);
                                                   }
                                               });
        if (!placed.empty())
        {
            m_HierarchyPanel.SetSelected(placed.front());
            for (size_t i = 1; i < placed.size(); ++i)
                m_HierarchyPanel.ToggleSelected(placed[i]);
        }
    }

    void EditorLayer::PlaceAsset(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position)
    {
        if (!m_AssetImports || !m_ActiveScene)
            return;
        if (PlayingHere())
            return Record(AssetError {AssetErrorCode::InvalidArgument, "Stop Play or Simulate before placing assets."});
        if (!AcceptPrefab(file))
            return;
        if (!parent && m_EditingPrefab)
            parent = m_ActiveScene->GetEntityByUUID(m_EditingPrefab->Root);
        if (file.extension() == ".hdr")
        {
            if (m_EditingPrefab)
                return Record(AssetError {AssetErrorCode::InvalidArgument, "Set the sky in the Scene tab."});
            std::error_code ec;
            if (!std::filesystem::is_regular_file(file, ec))
                return Record(AssetError {AssetErrorCode::NotFound,
                                          "Cannot use sky image " + file.generic_u8string() +
                                              (ec ? ": " + ec.message() : ": not a file")});
            auto settings = m_ActiveScene->GetEnvironmentSettings();
            settings.Map  = file.lexically_relative(KansFileSystem::GetProjectRoot());
            m_ActiveScene->SetEnvironmentSettings(settings);
            m_EditPending = true;
            m_Panels.Open(PanelID::SceneSettings);
            return;
        }
        if (AudioEditing::IsAudioFile(file))
        {
            PlaceAudio(file, parent, position);
            return;
        }
        if (file.extension() == ".vfxsystem")
        {
            // Its ID is known before the import, so the entity is there at once and plays when that is done.
            const AssetID system = FindAsset(file, AssetType::VfxSystem);
            if (!system.IsValid())
                return Record(
                    AssetError {AssetErrorCode::NotFound, file.filename().u8string() + " is not in the project"});
            m_HierarchyPanel.SetSelected(ParticleSystemEditing::PlaceParticleSystem(
                *m_ActiveScene, system, file.stem().u8string(), parent, position));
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
        const auto source = FindModelSource(file, true);
        if (!source)
        {
            OpenImporter(file); // Not a model: show it in the import panel instead.
            return;
        }
        // Always build: it is quick when up to date and picks up edited sources.
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        auto started   = m_AssetImports->Start(*source, options);
        if (const auto* failure = std::get_if<AssetError>(&started))
            return Record(*failure);
        m_PendingPlacement         = *source;
        m_PendingPlacementParent   = parent ? parent.GetUUID() : UUID(0);
        m_PendingPlacementPosition = position;
    }

    void EditorLayer::DropSprite(AssetID id, Entity parent, std::optional<glm::vec3> position)
    {
        if (!m_ActiveScene || PlayingHere())
            return;
        if (!parent && m_EditingPrefab)
            parent = m_ActiveScene->GetEntityByUUID(m_EditingPrefab->Root);
        if (position && m_ViewportPanel.Is2D() && parent &&
            glm::determinant(m_ActiveScene->GetWorldTransform(parent)) == 0)
            return Record(AssetError {AssetErrorCode::InvalidArgument, "Cannot place under a parent with zero scale."});
        for (const auto& choice : m_PropertiesPanel.AssetChoices())
            if (choice.Type == AssetType::Sprite && choice.ID == id)
            {
                auto placed = PlaceDroppedAssets(
                    *m_ActiveScene,
                    m_History,
                    parent,
                    position && m_ViewportPanel.SnapPlacement() ? m_ViewportPanel.DropOrigin() : position,
                    {{AssetType::Sprite, id, choice.Name}},
                    m_ViewportPanel.Is2D() && KansFileSystem::Sorting().PlaneXZ,
                    [&](Entity e) { m_ViewportPanel.SnapPlaced(e, m_ViewportPanel.SnapPlacement()); });
                if (!placed.empty())
                    m_HierarchyPanel.SetSelected(placed.front());
                return;
            }
    }

    void EditorLayer::DropAssets(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position)
    {
        const auto files = m_ContentBrowserPanel.Dragged(file);
        if (files.size() == 1 && !AcceptPrefab(file))
            return;
        if (files.size() == 1 && file.extension() == ".hdr")
            return PlaceAsset(file, parent, position);
        if (!PlayingHere() && std::all_of(files.begin(), files.end(), [](const auto& item) {
                const auto kind = Browser::KindOf(item, false);
                return kind == Browser::AssetKind::Texture || kind == Browser::AssetKind::Video ||
                       kind == Browser::AssetKind::Model || kind == Browser::AssetKind::Prefab ||
                       kind == Browser::AssetKind::Audio;
            }))
        {
            m_SceneAssetImports.Request(files);
            m_FilePlacements.push_back({files, {}, true, parent ? parent.GetUUID() : UUID(0), position});
            if (position && m_ViewportPanel.SnapPlacement())
                m_FilePlacements.back().SpriteOrigin = m_ViewportPanel.DropOrigin();
            return;
        }
        if (files.size() == 1)
            return PlaceAsset(file, parent, position);
        std::vector<std::filesystem::path> imported;
        for (const auto& item : files)
            if (AudioEditing::IsAudioFile(item) || item.extension() == ".vfxsystem" ||
                Browser::KindOf(item, false) == Browser::AssetKind::Model ||
                Browser::KindOf(item, false) == Browser::AssetKind::Prefab)
                PlaceAsset(item, parent, position);
            else if (m_ContentBrowserPanel.CanImport(item))
                imported.push_back(item);
        m_SceneAssetImports.Request(imported);
    }

    void EditorLayer::PlaceNextDrop()
    {
        if (m_Drops.empty() || !m_AssetImports || !m_ActiveScene || m_PendingPlacement || PlayingHere())
            return;
        auto snapshot = m_AssetImports->GetSnapshot();
        if (const auto* state = std::get_if<EditorAssetImportSnapshot>(&snapshot);
            !state || state->State == EditorAssetImportState::Building)
            return;
        const auto drop = std::move(m_Drops.front());
        m_Drops.pop_front();
        const auto parent = m_ActiveScene->GetEntityByUUID(drop.Parent);
        if (drop.Parent && !parent)
            return Record(AssetError {AssetErrorCode::NotFound, "The parent of " + drop.File.filename().u8string() + " was deleted."});
        PlaceAsset(drop.File, parent, drop.Position);
    }

    void EditorLayer::PlaceAudio(const std::filesystem::path& file, Entity parent, std::optional<glm::vec3> position)
    {
        m_PendingAudio.push_back({file, parent ? parent.GetUUID() : UUID(0), position, false});
        PlacePendingAudio();
    }

    void EditorLayer::PlacePendingAudio()
    {
        if (!m_AssetImports || !m_ActiveScene || PlayingHere() || m_PendingAudio.empty())
            return;
        auto        snapshot = m_AssetImports->GetSnapshot();
        const auto* state    = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        bool        busy     = !state || state->State == EditorAssetImportState::Building;
        for (auto it = m_PendingAudio.begin(); it != m_PendingAudio.end();)
        {
            const auto parent = m_ActiveScene->GetEntityByUUID(it->Parent);
            if (it->Parent && !parent)
            {
                Record(AssetError {AssetErrorCode::NotFound, "The parent of " + it->File.filename().u8string() + " was deleted."});
                it = m_PendingAudio.erase(it);
                continue;
            }
            // The clip keeps its ID through reimports, so a published one is placed at once.
            if (const AssetID clip = FindPublished(it->File, AssetType::AudioClip); clip.IsValid())
            {
                Entity entity = AudioEditing::PlaceAudioSource(*m_ActiveScene,
                                                               clip,
                                                               it->File.stem().u8string(),
                                                               parent,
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

    void EditorLayer::WatchAssetFolder()
    {
        if (!m_AssetImports)
            return;
        if (!m_Preferences.Get().AutoImportAssets)
            m_SceneAssetImports.ClearBackground();
        if (const auto change = m_AssetFolder.Poll())
        {
            for (auto* doc : m_Prefabs.FileDocuments<PrefabDocument>())
            {
                const auto& file = doc->File;
                if (std::find(change.Removed.begin(), change.Removed.end(), file) != change.Removed.end())
                {
                    doc->History().MarkRecovered();
                    Record(AssetError {AssetErrorCode::NotFound, file.filename().u8string() + " was deleted. Save to restore it."});
                }
                if (change.Modified.count(file) || std::find(change.Added.begin(), change.Added.end(), file) != change.Added.end())
                {
                    auto check = CheckEditorSource(file, doc->Disk);
                    if (auto error = std::get_if<AssetError>(&check))
                    {
                        if (doc->IsDirty() || (doc->Active() && (m_EditPending || ImGui::IsAnyItemActive())))
                            Record(*error);
                        else
                            doc->Load();
                    }
                }
            }
            if (m_Preferences.Get().AutoImportAssets && !change.Added.empty())
            {
                auto importers = m_AssetImports->CreateImporters();
                if (const auto* failure = std::get_if<AssetError>(&importers))
                    Record(*failure);
                else
                {
                    std::vector<std::filesystem::path> files;
                    for (const auto& file : change.Added)
                        if (std::get<ImporterRegistry>(importers).Supports(file))
                            files.push_back(file);
                    m_SceneAssetImports.Background(files);
                }
            }
            m_SceneAssetImports.UpdateBackground(change);
            // The script session lists the folder again with the browser.
            m_ContentBrowserPanel.Refresh();
            const auto isScript = [](const std::filesystem::path& file) { return file.extension() == ".cs"; };
            if (!m_Scripts.Enabled() && std::any_of(change.Added.begin(), change.Added.end(), isScript))
                OpenProjectScripts(); // The first script of the project.
            if (!change.Modified.empty())
            {
                auto files =
                    m_AssetImports->ImportsForChanges(change.Modified, m_SceneAssetImports.Expected(*m_AssetImports));
                if (const auto* error = std::get_if<AssetError>(&files))
                    Record(*error);
                else
                    m_SceneAssetImports.Request(std::get<std::vector<std::filesystem::path>>(files));
            }
            if (!change.Added.empty() || !change.Removed.empty())
            {
                std::set<std::filesystem::path> known;
                std::vector<std::filesystem::path> atlases;
                for (const auto& source : m_AssetImports->GetKnownSources())
                    if (source.Exists)
                    {
                        auto path = CanonicalFile(m_AssetImports->ResolveSourcePath(source.Path));
                        known.insert(path);
                        if (path.extension() == ".katlas")
                            atlases.push_back(path);
                    }
                // Changes to folder membership have no product edge for the build graph to follow yet.
                if (!atlases.empty())
                {
                    auto importers = m_AssetImports->CreateImporters();
                    if (auto* error = std::get_if<AssetError>(&importers))
                        Record(*error);
                    else
                    {
                        std::set<std::filesystem::path> affected;
                        const auto&                     root    = m_AssetImports->GetConfig().AssetDirectory;
                        auto                            collect = [&](const std::filesystem::path& file) {
                            auto  type = std::get<ImporterRegistry>(importers).Resolve(file);
                            auto* resolved = std::get_if<RegisteredImporter>(&type);
                            if (resolved && resolved->Name == "TextureImporter")
                                for (auto path = CanonicalFile(file); !path.empty() && path != path.root_path();
                                     path = path.parent_path())
                                    affected.insert(path);
                        };
                        for (auto& file : change.Added)
                            collect(file);
                        for (auto& file : change.Removed)
                            collect(file);
                        for (auto& atlas : atlases)
                        {
                            if (affected.empty())
                                break;
                            if (std::find(change.Removed.begin(), change.Removed.end(), atlas) != change.Removed.end())
                                continue;
                            auto parsed = ReadSpriteAtlas(atlas);
                            if (auto* error = std::get_if<AssetError>(&parsed))
                            {
                                Record(*error);
                                continue;
                            }
                            for (auto& name : std::get<SpriteAtlasSettings>(parsed).Sources)
                                if (affected.count(CanonicalFile(root / std::filesystem::u8path(name))))
                                {
                                    m_SceneAssetImports.Request({atlas});
                                    break;
                                }
                        }
                    }
                }
                // What the editor wrote itself is registered already.
                const auto isKnown = [&](const auto& file) { return known.count(CanonicalFile(file)) != 0; };
                m_RegisterSources |= std::any_of(change.Added.begin(), change.Added.end(), [&](const auto& file) {
                    return !isScript(file) && !isKnown(file);
                }) || std::any_of(change.Removed.begin(), change.Removed.end(), isKnown);
            }
        }
        if (!m_RegisterSources)
            return;
        const auto  snapshot = m_AssetImports->GetSnapshot();
        const auto* status   = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        if (!status || status->State == EditorAssetImportState::Building)
            return;
        m_RegisterSources = false;
        m_ContentBrowserPanel.RefreshAll();
    }

    void EditorLayer::UpdateMaterialThumbnails()
    {
        if (!m_AssetImports || !m_Assets || !m_MaterialThumbnails)
            return;
        const auto snapshot = m_AssetImports->GetSnapshot();
        const auto* status = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        m_MaterialThumbnails->Update(status && status->State != EditorAssetImportState::Building,
                                    [this](AssetID id, uint32_t size) -> std::vector<uint8_t> {
            for (const auto& choice : m_PropertiesPanel.AssetChoices())
                if (choice.ID == id && choice.Type != AssetType::Material)
                {
                    if (choice.Type == AssetType::Prefab)
                        return m_MaterialThumbnails->RenderPrefab(*m_Assets, id, size);
                    if (!m_VfxThumbnails)
                        m_VfxThumbnails = CreateScope<VfxThumbnailRenderer>(m_Assets.get());
                    return m_VfxThumbnails->Render(id, size, [&] { return CompileVfxThumbnail(id, choice.Type); });
                }
            if (!m_Assets->Request<MaterialDataAsset>(id).IsReady())
                return {};
            MaterialPreviewOptions options;
            options.Size = {size, size};
            if (auto image = m_ThumbnailRenderer->RenderThumbnail(id, options))
                return std::move(image->Pixels);
            return {};
        }, !m_Play.IsActive() && !ImGui::GetDragDropPayload() && !ImGui::IsMouseDragging(0) &&
               !m_ViewportPanel.IsGizmoDragging());
    }

    std::future<Vfx::CompileResult> EditorLayer::CompileVfxThumbnail(AssetID id, AssetType type)
    {
        if (type == AssetType::VfxSystem)
        {
            const auto snapshot = m_Assets->Request<VfxSystemAsset>(id);
            if (!snapshot.IsReady())
                return {};
            std::promise<Vfx::CompileResult> done;
            Vfx::CompileResult               result;
            result.Product = snapshot.Asset->GetData();
            done.set_value(std::move(result));
            return done.get_future();
        }
        return std::async(std::launch::async,
                          [id, files = ProjectVfxAssets(AssetType::VfxModule), emitters = ProjectEmitterResolver(),
                           meshes = ProjectMeshResolvers(false)]() -> Vfx::CompileResult {
            try
            {
                VfxSystemEditing::ModuleLibrary modules; // Reads every module file: not in a frame of the editor.
                modules.Load(files);
                return Vfx::Compile(VfxSystemEditing::WrapEmitter(emitters(id)), emitters, modules.Resolver(), {}, meshes.first,
                                    meshes.second);
            }
            catch (const std::exception& error)
            {
                Vfx::CompileResult failed;
                Vfx::Diagnostic    reason;
                reason.Message = error.what();
                failed.Errors  = {reason};
                return failed;
            }
        });
    }

    AssetID EditorLayer::FindAsset(const std::filesystem::path& file, AssetType type)
    {
        std::error_code error;
        const auto      wanted = std::filesystem::weakly_canonical(file, error);
        for (const auto& choice : m_PropertiesPanel.AssetChoices())
            if (choice.Type == type && choice.SourcePath == wanted)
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
        const AssetID parent = FindAsset(file, AssetType::Material);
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
        if (!m_AssetImports || directory.empty() || m_AssetImports->IsReadOnly(directory))
        {
            Record(AssetError {AssetErrorCode::InvalidArgument, "Choose a writable folder in the project."});
            return {};
        }
        auto created = MaterialEditorPanel::CreateSource(directory, stem + "_Instance", parent);
        if (const auto* error = std::get_if<AssetError>(&created))
        {
            Record(*error);
            return {};
        }
        const auto target = std::get<std::filesystem::path>(created);
        Record(StartSavedSource(*m_AssetImports, target));
        m_ContentBrowserPanel.Refresh();
        return target;
    }

    std::optional<EditorLayer::SlotTarget> EditorLayer::ReadSlot(Entity part, uint32_t slot)
    {
        if (!part)
            return std::nullopt;
        SlotTarget target {part.GetUUID(), slot};
        if (part.HasComponent<MeshComponent>())
        {
            const auto& mesh = part.GetComponent<MeshComponent>();
            target.Mesh = mesh.Mesh;
            if (slot < mesh.Materials.size())
                target.PreviousMaterial = mesh.Materials[slot];
        }
        else if (part.HasComponent<EditableMeshComponent>())
        {
            const auto& mesh = part.GetComponent<EditableMeshComponent>();
            if (slot >= MaterialSlotCount(mesh))
                return std::nullopt;
            target.Editable = true;
            if (slot < mesh.Materials.size())
                target.PreviousMaterial = mesh.Materials[slot];
        }
        else
            return std::nullopt;
        return target;
    }

    void EditorLayer::CreateSlotInstance(AssetID parent, const std::filesystem::path& source, const SlotParts& parts)
    {
        if (!m_AssetImports)
            return;
        if (PlayingHere())
            return Record(AssetError {AssetErrorCode::InvalidArgument, "Stop Play or Simulate before assigning materials."});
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
        const bool plugin = m_AssetImports->IsReadOnly(source);
        const auto directory = plugin ? m_AssetImports->GetConfig().AssetDirectory : source.parent_path();
        const auto target = WriteMaterialInstance(parent, directory, stem);
        if (target.empty())
            return;
        if (plugin)
            m_ContentBrowserPanel.Reveal(target);
        // A second creation supersedes only the overlapping slots of an earlier request.
        for (auto& pending : m_PendingSlotInstances)
        {
            auto& targets = pending.Targets;
            targets.erase(std::remove_if(targets.begin(), targets.end(), [&](const SlotTarget& old) {
                return std::find(parts.begin(), parts.end(), std::make_pair(old.Part, old.Slot)) != parts.end();
            }), targets.end());
        }
        PendingSlotInstance pending {target, {}};
        if (m_ActiveScene)
            for (const auto& [id, slot] : parts)
                if (auto state = ReadSlot(m_ActiveScene->GetEntityByUUID(id), slot))
                    pending.Targets.push_back(*state);
        m_PendingSlotInstances.push_back(std::move(pending));
        OpenMaterial(target);
    }

    void EditorLayer::AssignPendingSlotInstances()
    {
        if (!m_ActiveScene || PlayingHere())
            return;
        bool changed = false;
        auto assigned = [&](const PendingSlotInstance& pending) {
            if (pending.Targets.empty())
                return true;
            const AssetID instance = FindAsset(pending.File, AssetType::Material);
            if (!instance.IsValid())
                return false;
            for (const auto& target : pending.Targets)
            {
                const Entity part = m_ActiveScene->GetEntityByUUID(target.Part);
                const auto current = ReadSlot(part, target.Slot);
                if (current && current->Editable == target.Editable && current->Mesh == target.Mesh &&
                    current->PreviousMaterial == target.PreviousMaterial)
                    changed |= AssignMaterial(*m_ActiveScene, part, target.Slot, instance);
            }
            return true;
        };
        m_PendingSlotInstances.erase(
            std::remove_if(m_PendingSlotInstances.begin(), m_PendingSlotInstances.end(), assigned),
            m_PendingSlotInstances.end());
        if (changed)
            m_History.Record(*m_ActiveScene);
    }

    bool EditorLayer::BakeProbes(UUID only, bool start, bool volume)
    {
        if (m_EditingPrefab || !m_Viewport || !m_ActiveScene || !m_AssetImports || PlayingHere() || m_ProbeBake.Progress ||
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
        if (job.Cancelled || !m_AssetImports || job.Owner.lock() != m_ActiveScene || PlayingHere())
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
        if (!m_PendingPlacement || !m_ActiveScene || !m_AssetImports || PlayingHere())
            return;
        // Stop may restore the edit scene before the importer has published this drop.
        const auto snapshot = m_AssetImports->GetSnapshot();
        if (const auto* failure = std::get_if<AssetError>(&snapshot))
            return Record(*failure);
        const auto& state = std::get<EditorAssetImportSnapshot>(snapshot);
        if (state.State == EditorAssetImportState::Building)
            return;
        const auto source = *m_PendingPlacement;
        const auto parent = std::exchange(m_PendingPlacementParent, UUID(0));
        const auto position = std::exchange(m_PendingPlacementPosition, {});
        m_PendingPlacement.reset();
        if (state.Source == source && state.Error)
            return Record(*state.Error);
        const AssetID model = FindPublishedModel(source);
        if (!model.IsValid())
            return Record(AssetError {AssetErrorCode::NotFound, "The import did not produce a model or prefab."});
        if (parent && !m_ActiveScene->GetEntityByUUID(parent))
            return Record(AssetError {AssetErrorCode::NotFound, "The parent was deleted."});
        std::string name = "Model";
        if (auto  sources = m_AssetImports->GetSources();
            auto* list    = std::get_if<std::vector<SourceAssetMetadata>>(&sources))
            for (const auto& metadata : *list)
                if (metadata.sourceAssetID == source)
                    name = metadata.Path.GetPath().stem().u8string();
        m_HierarchyPanel.SetSelected(PlaceModel(*m_ActiveScene, model, name, parent, position));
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
        if (PlayingHere() || pending.Version != m_History.Version() ||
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
        if (!m_ActiveScene || PlayingHere() || !entity || m_HierarchyPanel.SelectionSize() != 1 ||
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

    void EditorLayer::BindScenePanels()
    {
        m_HierarchyPanel.PrefabRoot         = m_EditingPrefab ? m_EditingPrefab->Root : UUID(0);
        m_PropertiesPanel.OpenSceneSettings = m_HierarchyPanel.OpenSceneSettings = {};
        if (!m_EditingPrefab)
            m_PropertiesPanel.OpenSceneSettings =
                m_HierarchyPanel.OpenSceneSettings = [this] { m_Panels.Open(PanelID::SceneSettings); };
        m_HierarchyPanel.SetScene(m_ActiveScene);
        m_TimelinePanel.SyncScene();
        m_ViewportPanel.SetContext(m_ActiveScene, m_Viewport.get());
    }

    void EditorLayer::SwapSceneState(SceneTabState& state)
    {
        using std::swap;
        swap(m_ActiveScene, state.ActiveScene);
        swap(m_History, state.History);
        swap(m_PendingView, state.PendingView);
        swap(m_PendingAudio, state.PendingAudio);
        swap(m_PendingCloth, state.PendingCloth);
        swap(m_PendingPlacement, state.PendingPlacement);
        swap(m_PendingPlacementParent, state.PendingPlacementParent);
        swap(m_PendingPlacementPosition, state.PendingPlacementPosition);
        swap(m_PendingSlotInstances, state.PendingSlotInstances);
        swap(m_PendingVideoTargets, state.PendingVideoTargets);
        swap(m_Drops, state.Drops);
        swap(m_OutsideFiles, state.OutsideFiles);
        swap(m_FilePlacements, state.FilePlacements);
        swap(m_Viewport->Visibility(), state.Visibility);
    }

    bool EditorLayer::SwitchSceneTab(std::shared_ptr<SceneTabState> next)
    {
        if (next == m_EditingPrefab)
            return true;
        if (!FinishClothPaint())
            return false;
        auto& previous = m_EditingPrefab ? *m_EditingPrefab : m_Level;
        auto& target   = next ? *next : m_Level;
        if (m_PropertiesPanel.ConsumeDeferredEdit() || m_EditPending)
            CommitSceneEdits();
        m_TimelinePanel.StopPreview();
        m_AudioPreview.Stop();
        previous.VideoPlayer  = m_VideoPreview.ActivePlayer();
        previous.VideoTime    = m_VideoPreview.Time();
        previous.VideoPlaying = m_VideoPreview.IsPlaying();
        m_VideoPreview.End();
        m_PropertiesPanel.ClearPendingPicks();
        m_SceneSettingsPanel.ResetScene();
        if (PlayingHere())
        {
            m_ResumeLevel = m_Play.GetState() == ScenePlaySession::State::Playing;
            m_Play.Pause();
            if (m_GameInput.Owned)
                ReleaseGameInput();
        }
        else
            m_ActiveScene->SetAudioEngine(nullptr);
        previous.Camera = m_ViewportPanel.GetCameraState();
        previous.Selection.clear();
        for (auto entity : m_HierarchyPanel.GetSelection())
            previous.Selection.push_back(entity.GetUUID());
        SwapSceneState(previous);
        SwapSceneState(target);
        m_EditingPrefab = std::move(next);
        m_Viewport->SetScene(m_ActiveScene, {}, true);
        ApplyPreviewLight();
        BindScenePanels();
        if (PlayingHere() && std::exchange(m_ResumeLevel, false))
            m_Play.Play(*m_ActiveScene);
        m_PropertiesPanel.SetPlaying(PlayingHere());
        if (auto player = m_ActiveScene->GetEntityByUUID(target.VideoPlayer))
        {
            m_VideoPreview.Begin(*m_ActiveScene, player, target.VideoTime);
            if (target.VideoPlaying)
                m_VideoPreview.Play();
        }
        m_ViewportPanel.SetCameraState(target.Camera);
        for (auto id : target.Selection)
            m_HierarchyPanel.ToggleSelected(m_ActiveScene->GetEntityByUUID(id));
        m_EditPending = false;
        if (!PlayingHere() && m_AssetImports)
            ResumePendingEdits();
        return true;
    }

    std::variant<std::monostate, AssetError> EditorLayer::ActivateScene(Ref<Scene> scene, std::filesystem::path path)
    {
        KANS_PROFILE_SCOPE("Activate scene");
        if (!scene || !m_Viewport)
            return AssetError {AssetErrorCode::InvalidArgument, "Scene/renderer unavailable"};
        if (!FinishClothPaint())
            return AssetError {AssetErrorCode::InvalidArgument, m_SceneFileError};
        const auto viewport = m_Viewport->GetSize();
        scene->OnViewportResize(std::max(1u, viewport.x), std::max(1u, viewport.y));
        m_TimelinePanel.EndTake("Scene changed.");
        SaveViewState(); // The scene being left keeps its camera.
        // Leaving a playing scene drops its runtime state; the edit-time state is not kept.
        if (m_ActiveScene)
        {
            m_Play.Discard(*m_ActiveScene);
            m_ActiveScene->SetAudioEngine(nullptr); // The new scene takes it on the next update.
        }
        CancelFileDrops();
        // A pending assignment belongs to this edit scene, even when the next one reuses its UUIDs.
        m_PropertiesPanel.ClearPendingPicks();
        m_SceneSettingsPanel.ResetScene();
        m_PendingPlacement.reset();
        m_PendingPlacementParent = 0;
        m_PendingPlacementPosition.reset();
        m_PendingSlotInstances.clear();
        m_PendingAudio.clear();
        m_Drops.clear();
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
        m_TimelinePanel.Recorder = m_ViewState ? m_ViewState->Recorder() : TakeSettings {};
        const bool firstView = !path.empty() && path != m_ScenePath && !saved;
        if (saved)
            m_ViewportPanel.SetCameraState(*saved);
        m_Viewport->SetScene(m_ActiveScene, std::move(visibilityKey));
        BindScenePanels();
        m_CameraEntity       = {};
        m_SecondCameraEntity = {};
        m_ScenePath          = std::move(path);
        std::error_code timeError;
        m_SceneDiskTime = std::filesystem::last_write_time(m_ScenePath, timeError);
        m_RecoveredScene = false;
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

    std::variant<std::monostate, AssetError> EditorLayer::OpenScene(const std::filesystem::path& path, bool allowAsync)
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
        if (allowAsync && !OffscreenSession::Current && (AsyncSceneOpenEnabled() || m_WaitForScene))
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
        m_ImportingScene = false;
        m_OpeningScenePath.clear();
        m_OpeningMaterials.clear();
        m_SceneOpenTotal = m_SceneOpenPending = 0;
    }

    void EditorLayer::BeginOpeningAssets()
    {
        m_OpeningScene->SetPrefabAssetManager(m_Assets.get());
        m_OpeningScene->BeginLoad({}, false);
        const auto state = m_OpeningScene->GetLoadState();
        for (const auto& [key, failure] : state.Assets.Items)
            if (!failure && (key.second == AssetType::Material || key.second == AssetType::Shader))
                m_OpeningMaterials.push_back(key);
    }

    bool EditorLayer::OpeningAssetsPending(const SceneLoadState& state, std::chrono::steady_clock::time_point deadline)
    {
        const auto pending = state.PendingCount();
        const auto& cache = m_Viewport->GetAssetCache();
        if (cache && !pending && (m_WaitForScene || !state.HasFailures()))
            while (!m_OpeningMaterials.empty() && std::chrono::steady_clock::now() < deadline)
            {
                const auto [id, type] = m_OpeningMaterials.front();
                m_OpeningMaterials.pop_front();
                if (state.Assets.Items.count({id, type}))
                    continue;
                if (type == AssetType::Shader)
                    cache->GetShader(id);
                else
                    cache->GetMaterialBindings(id);
            }
        m_SceneOpenPending = pending + (cache ? m_OpeningMaterials.size() : 0);
        m_SceneOpenTotal = (std::max)(m_SceneOpenTotal, m_SceneOpenPending);
        return m_SceneOpenPending && (m_WaitForScene || !state.HasFailures());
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
            if (auto* error = std::get_if<AssetError>(&candidate))
            {
                error->Message = result->Path.generic_u8string() + ": " + error->Message;
                Record(*error);
                return;
            }
            m_OpeningScene     = std::get<Ref<Scene>>(std::move(candidate));
            m_OpeningScenePath = std::move(result->Path);
            if (m_WaitForScene)
            {
                std::set<SourceAssetID> sources;
                for (auto id : CollectSceneAssetReferences(*document))
                    if (!IsBuiltinAsset(id))
                        sources.insert(id.GetSourceID());
                if (!sources.empty())
                {
                    auto started = m_AssetImports->StartScene({sources.begin(), sources.end()});
                    if (std::holds_alternative<std::monostate>(started))
                    {
                        m_ImportingScene = true;
                        return;
                    }
                    Record(started);
                }
            }
            BeginOpeningAssets();
            return;
        }
        if (!m_OpeningScene)
            return;
        if (m_ImportingScene)
        {
            if (m_AssetImports->CheckIdle())
                return;
            m_ImportingScene = false;
            BeginOpeningAssets();
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(m_WaitForScene ? 32 : 4);
        m_OpeningScene->PumpLoad(deadline);
        if (OpeningAssetsPending(m_OpeningScene->GetLoadState(), deadline))
            return;
        m_OpeningMaterials.clear();
        auto path     = std::exchange(m_OpeningScenePath, {});
        auto scene    = std::move(m_OpeningScene);
        auto activate = [this, scene = std::move(scene), path]() mutable {
            Record(FinishOpenScene(std::move(scene), std::move(path)));
        };
        CommitSceneEdits();
        if (m_EditingPrefab && !ShowLevel())
            return;
        if (m_History.Version() != m_SceneOpenVersion || m_ViewportPanel.GetClothPaint().IsDirty())
            ConfirmDiscard("opening " + path.filename().u8string(), std::move(activate));
        else
            activate();
    }

    std::variant<std::monostate, AssetError> EditorLayer::FinishOpenScene(Ref<Scene> scene, std::filesystem::path path)
    {
        auto activated = ActivateScene(std::move(scene), std::move(path));
        if (!std::holds_alternative<std::monostate>(activated))
            return activated;
        if (!OffscreenSession::Current && (m_WaitForScene || AsyncSceneOpenEnabled()))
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
        if (m_DeferProjectImports)
        {
            if (m_WaitForScene || m_ImportingScene || m_AssetImports->CheckIdle())
                return;
            StartProjectImports();
        }
        if (m_AssetImports && !m_PendingPlacement && !m_RegisterSources)
            Record(m_SceneAssetImports.StartNext(*m_AssetImports));
        ImportVfxAssets();
        // What is still to be imported is no failure of the scene.
        if (m_AssetImports && m_Assets)
            m_Assets->SetExpectedSources(m_SceneAssetImports.Expected(*m_AssetImports));
    }

    std::variant<std::monostate, AssetError> EditorLayer::SaveScene(const std::filesystem::path& path)
    {
        if (m_TestStep)
            return AssetError {AssetErrorCode::InvalidArgument, "Finish or cancel tests first"};
        if (m_AssetImports && m_AssetImports->IsReadOnly(path))
            return AssetError {AssetErrorCode::InvalidArgument, "Plugin content is read-only"};
        if (m_Play.IsActive())
            return AssetError {AssetErrorCode::InvalidArgument, "Stop play mode before saving the scene"};
        if (!m_EditingPrefab)
            CommitSceneEdits();
        auto resolved = SceneFilePath(m_AssetImports.get(), path);
        if (const auto* error = std::get_if<AssetError>(&resolved))
            return *error;
        auto fullPath = std::get<std::filesystem::path>(std::move(resolved));
        if (m_RecoveredScene && SameEditorSource(m_ScenePath, fullPath))
        {
            std::error_code ec;
            const auto      stamp = std::filesystem::last_write_time(fullPath, ec);
            if (ec && ec != std::errc::no_such_file_or_directory)
                return AssetError {AssetErrorCode::IoError, fullPath.u8string() + ". " + ec.message()};
            if (!ec && stamp != m_SceneDiskTime)
                return AssetError {AssetErrorCode::IoError, "Scene changed on disk. Open it again or use Save As."};
        }
        auto saved    = SceneSerializer(LevelScene()).SerializeChecked(fullPath);
        if (const auto* error = std::get_if<AssetError>(&saved))
            return *error;
        if (m_Autosave)
            m_Autosave->SceneSaved(m_ScenePath);
        m_ScenePath = std::move(fullPath);
        std::error_code timeError;
        m_SceneDiskTime = std::filesystem::last_write_time(m_ScenePath, timeError);
        m_RecoveredScene    = false;
        const auto sceneKey = EditorVisibilityStore::ProjectKey(m_ScenePath, KansFileSystem::GetProjectRoot());
        if (m_Viewport)
        {
            auto& visibility = m_EditingPrefab ? m_Level.Visibility : m_Viewport->Visibility();
            visibility.SetSceneKey(sceneKey);
            visibility.Save();
        }
        if (m_ViewState)
        {
            // Save As: the new file starts with the view it was saved from.
            m_ViewState->RenameScene(sceneKey);
            SaveViewState();
        }
        LevelHistory().MarkSaved();
        // The launcher shows the project with the view it was saved from.
        if (!m_EditingPrefab && m_Viewport && m_Viewport->RequestSnapshot())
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
        if (m_Inspection)
            return;
        if (auto* doc = CurrentPrefab(); m_EditingPrefab && doc)
        {
            doc->Save();
            return;
        }
        if (m_ScenePath.empty())
            m_SceneDialog = SceneDialog::Save;
        else
            Record(SaveScene(m_ScenePath));
    }

    std::vector<EditorLayer::DirtyDocument> EditorLayer::DirtyDocuments(const std::string& panel, bool closingPanel)
    {
        std::vector<DirtyDocument> documents;
        const auto                 include    = [&](const char* id) { return panel.empty() || panel == id; };
        const auto                 reload     = [](auto& editor) { return editor.Open(editor.GetFile(), true); };
        const auto                 discard    = [](auto& editor) { return editor.Discard(); };
        const auto                 hideDraft  = [&](const std::filesystem::path& file) {
            if (closingPanel && file == m_MaterialParameterCollectionPanel.GetFile())
            {
                const auto& drafts = m_MaterialParameterCollectionPanel.m_Documents;
                auto        it     = drafts.find(file);
                if (it != drafts.end() && it->second.Dirty() && !it->second.UserEdited)
                    return true;
            }
            const auto* doc = m_AssetTools.WorkingCopy(file, false);
            return closingPanel && doc && doc->Dirty();
        };
        auto discardSource = [&](const std::filesystem::path& file, auto restore) {
            if (closingPanel || m_AssetTools.WorkingCopy(file, false) ||
                m_MaterialParameterCollectionPanel.m_Documents.count(file))
                documents.back().Discard = [this, file, closingPanel, restore] {
                    if (closingPanel && !restore())
                        return false;
                    if (auto* doc = m_AssetTools.WorkingCopy(file, false))
                        doc->Reset({}, {});
                    if (!closingPanel)
                        if (auto& drafts = m_MaterialParameterCollectionPanel.m_Documents; drafts.count(file))
                            drafts.at(file).Reset({}, {});
                    return true;
                };
        };
        const auto standalone = [&](const char* id, auto& editor, auto restore, auto capture) {
            if (!include(id) || !editor.IsDirty() || hideDraft(editor.GetFile()))
                return;
            const auto name =
                editor.GetFile().empty() ? "the new mixer layout" : editor.GetFile().filename().u8string();
            documents.push_back({[&editor, capture](AutosaveBatch& batch) { batch.push_back(capture(editor)); },
                                 name,
                                 [this, &editor, id] {
                                     if (editor.Save())
                                         return true;
                                     m_Panels.Open(id);
                                     Record(AssetError {AssetErrorCode::IoError, editor.GetStatus()});
                                     return false;
                                 }});
            discardSource(editor.GetFile(), [this, &editor, restore] {
                if (restore(editor))
                    return true;
                Record(AssetError {AssetErrorCode::IoError, editor.GetStatus()});
                return false;
            });
        };
        auto draft = [&](const std::filesystem::path& file, const char* kind, auto lookup) {
            documents.emplace_back(
                [file, kind, lookup](AutosaveBatch& batch) { batch.push_back(CopyText(file, kind, *lookup(file))); },
                file.filename().u8string(),
                [this, file, lookup] {
                    auto* doc = lookup(file);
                    if (!doc || !doc->Dirty())
                        return true;
                    if (m_AssetImports && m_AssetImports->IsReadOnly(file))
                    {
                        Record(AssetError {AssetErrorCode::InvalidArgument, "Plugin content is read-only."});
                        return false;
                    }
                    if (auto error = doc->Save(file, doc->Current))
                    {
                        Record(*error);
                        return false;
                    }
                    if (m_AssetImports)
                        Record(StartSavedSource(*m_AssetImports, file));
                    return true;
                },
                [file, lookup] {
                    if (auto* doc = lookup(file))
                        doc->Reset({}, {});
                    return true;
                });
        };
        if (panel.empty())
        {
            for (const auto& file : m_MaterialEditor.UnsavedDrafts())
                draft(
                    file, "Material", [this](const auto& path) { return m_MaterialEditor.ToolDocument(path, false); });
            for (const auto& file : m_MaterialParameterCollectionPanel.UnsavedDrafts())
                draft(file, "Parameter collection", [this](const auto& path) {
                    return m_MaterialParameterCollectionPanel.ToolDocument(path, false);
                });
            for (const auto& [file, timeline] : m_TimelinePanel.m_ToolDocuments)
                if (timeline.Dirty())
                    draft(file, "Timeline draft", [this](const auto& path) {
                        return m_TimelinePanel.ToolDocument(path, false);
                    });
        }
        standalone(PanelID::PhysicsMaterial, m_PhysicsMaterialPanel, reload, [](const auto& item) {
            return CopySource(item.GetFile(), "Physics material", item.GetValues(), [](const auto& data) {
                return YAML::Dump(EncodePhysicsMaterialNode(data));
            });
        });
        standalone(PanelID::RenderTexture, m_RenderTexturePanel, reload, [](const auto& item) {
            return CopySource(item.GetFile(), "Render texture", item.GetValues(), SerializeRenderTexture);
        });
        standalone(
            PanelID::MaterialParameterCollections, m_MaterialParameterCollectionPanel, reload, [](const auto& item) {
                const auto& draft = item.m_Documents.at(item.GetFile());
                if (draft.Dirty() && !ImGui::IsAnyItemActive())
                    return CopyText(item.GetFile(), "Parameter collection", draft);
                return CopySource(
                    item.GetFile(), "Parameter collection", item.m_Data, SerializeMaterialParameterCollection);
            });
        standalone(PanelID::AudioMixer, m_AudioMixerPanel, discard, [](const auto& item) {
            return CopySource(item.GetFile(), "Audio mixer", item.GetDocument().Get(), AudioMixerEditing::ToText);
        });
        standalone(PanelID::MusicSet, m_MusicSetPanel, reload, [](const auto& item) {
            return CopySource(item.GetFile(), "Music set", item.GetDocument().Get(), SerializeMusicSet);
        });
        standalone(PanelID::AudioAttenuation, m_AudioAttenuationPanel, reload, [](const auto& item) {
            return CopySource(item.GetFile(), "Audio attenuation", item.GetDocument().Get(), SerializeAudioAttenuation);
        });
        standalone(PanelID::ActionMarkers, m_ActionMarkersPanel, reload, [](const auto& item) {
            return CopySource(item.GetFile(), "Action markers", item.GetDocument().Get(), ActionMarkerEditing::ToText);
        });
        standalone(PanelID::ProjectSettings, m_ProjectSettingsPanel, discard, [](const auto& item) {
            return CopySource(item.GetFile(), "Project settings", item.Snapshot(), [](const ProjectFile& project) {
                return ProjectSourceText(project, TemplateVersion::Preserve);
            });
        });
        if (include(PanelID::AssetImporter) && m_ProductImportPanel.IsDirty())
        {
            documents.push_back({[this](AutosaveBatch& batch) {
                                     batch.push_back(
                                         CopySource(m_ProductImportPanel.SelectedFile(),
                                                    "Import settings",
                                                    m_ProductImportPanel.GetDraft().Settings(),
                                                    [importer = m_ProductImportPanel.m_Importer,
                                                     source = m_ProductImportPanel.m_Selected](const auto& value) {
                                                        YAML::Node node;
                                                        node["Source"] = source.ToString();
                                                        node["Importer"] = importer;
                                                        node["Settings"] = value;
                                                        return YAML::Dump(node);
                                                    }));
                                 },
                                 m_ProductImportPanel.SelectedFile().filename().u8string() + " import settings",
                                 [this] {
                                     if (m_ProductImportPanel.Save())
                                         return true;
                                     m_Panels.Open(PanelID::AssetImporter);
                                     Record(AssetError {AssetErrorCode::IoError, m_ProductImportPanel.GetError()});
                                     return false;
                                 }});
            if (closingPanel)
                documents.back().Discard = [this] {
                    m_ProductImportPanel.Discard();
                    return true;
                };
        }
        if (include(PanelID::VolumeProfile) && IsVolumeDirty() && !hideDraft(m_VolumePath))
        {
            documents.push_back({[this](AutosaveBatch& batch) {
                                     batch.push_back(
                                         CopySource(m_VolumePath, "Volume", m_VolumeProfile, SerializeVolumeProfile));
                                 },
                                 m_VolumePath.filename().u8string(),
                                 [this] { return SaveVolumeProfile(); }});
            discardSource(m_VolumePath, [this] { return LoadVolumeProfile(m_VolumePath); });
        }
        if (include(PanelID::Retarget) && IsRetargetDirty() && !hideDraft(m_Retarget.Path))
        {
            documents.push_back({[this](AutosaveBatch& batch) {
                                     batch.push_back(CopySource(
                                         m_Retarget.Path, "Retarget", m_Retarget.Profile, SerializeRetargetProfile));
                                 },
                                 m_Retarget.Path.filename().u8string(),
                                 [this] { return SaveRetarget(); }});
            discardSource(m_Retarget.Path, [this, path = m_Retarget.Path] { return LoadRetarget(path); });
        }
        if (include(PanelID::Timeline))
        {
            auto& timeline = m_TimelinePanel;
            auto  add      = [&](const std::filesystem::path&         file,
                                 const TimelineData&                  data,
                                 const TimelineAudioEditing::History& history,
                                 size_t                               depth) {
                if (closingPanel && history.Document.Dirty() && !history.Document.UserEdited && !history.HasPending())
                    return;
                documents.emplace_back(
                    [file, &data, &history, depth](AutosaveBatch& batch) {
                        if (history.HasPending() || !history.Document.Dirty())
                            batch.push_back(CopySource(file, "Timeline", data, TimelineImporter::SerializeSource));
                        else
                            batch.push_back(CopyText(file, "Timeline", history.Document));
                        batch.back().Depth = depth;
                    },
                    file.filename().u8string(),
                    [this, file] {
                        auto& panel = m_TimelinePanel;
                        panel.StopPreview();
                        bool saved = false;
                        if (file == panel.m_File)
                            saved = panel.SaveChanges(false);
                        else
                            for (auto& parent : panel.m_Parents)
                                if (parent.File == file)
                                {
                                    saved = panel.Write(file, parent.Data, parent.ID, parent.Original);
                                    if (saved)
                                        parent.Dirty = false;
                                    break;
                                }
                        if (!saved)
                        {
                            m_Panels.Open(PanelID::Timeline);
                            Record(AssetError {AssetErrorCode::IoError, panel.GetStatus()});
                        }
                        return saved;
                    },
                    [this, file] {
                        auto& panel = m_TimelinePanel;
                        panel.StopPreview();
                        if (file == panel.m_File)
                            panel.Reload(false);
                        for (auto& parent : panel.m_Parents)
                            if (parent.File == file)
                            {
                                const auto& disk = parent.Original.Text;
                                parent.Data = disk.empty() ? TimelineData {} : DecodeTimelineNode(YAML::Load(disk));
                                parent.History.Reset(parent.Data, disk);
                                parent.Dirty = false;
                            }
                        if (!panel.m_Dirty && std::none_of(panel.m_Parents.begin(),
                                                           panel.m_Parents.end(),
                                                           [](const auto& parent) { return parent.Dirty; }))
                        {
                            panel.DiscardChanges();
                            if (!panel.IsLoaded())
                                m_Panels.Close(PanelID::Timeline);
                        }
                        return true;
                    });
            };
            size_t depth = timeline.m_Parents.size();
            if (timeline.m_Dirty)
                add(timeline.m_File, timeline.Data(), timeline.m_History, depth);
            for (auto it = timeline.m_Parents.rbegin(); it != timeline.m_Parents.rend(); ++it)
            {
                --depth;
                if (it->Dirty)
                    add(it->File, it->Data, it->History, depth);
            }
        }
        if (panel.empty())
            for (auto* window : AssetEditors())
                for (auto* tab : window->FileDocuments<AssetEditorDocument>())
                    if (tab->IsDirty())
                    {
                        const auto file = tab->GetFile();
                        documents.push_back({[tab](AutosaveBatch& batch) { batch.push_back(tab->CaptureAutosave()); },
                                             file.filename().u8string(),
                                             [this, window, file] {
                                                 // Resolve again after the dialog. Tabs may have moved or closed in
                                                 // another host.
                                                 auto* current = window->Find(file);
                                                 if (current && current->Save())
                                                     return true;
                                                 window->Focus(file);
                                                 if (window == &m_Prefabs && current)
                                                     return false;
                                                 Record(AssetError {AssetErrorCode::IoError,
                                                                    "Could not save " + file.filename().u8string()});
                                                 return false;
                                             }});
                    }
        auto& paint = m_ViewportPanel.GetClothPaint();
        if (include(PanelID::Viewport) && paint.IsDirty())
            documents.push_back({[&paint](AutosaveBatch& batch) {
                                     batch.push_back(CopySource(paint.Session().GetFile(),
                                                                "Cloth",
                                                                paint.Session().GetData(),
                                                                [entity = paint.Session().GetEntity(),
                                                                 asset = paint.Session().GetAsset()](const auto& data) {
                                                                    YAML::Node node;
                                                                    node["Entity"] = uint64_t(entity);
                                                                    node["Asset"]  = asset.ToString();
                                                                    node["Data"]   = EncodeClothNode(data);
                                                                    return YAML::Dump(node);
                                                                }));
                                 },
                                 paint.Session().GetFile().filename().u8string(),
                                 [this, &paint] {
                                     if (paint.Save())
                                         return true;
                                     Record(AssetError {AssetErrorCode::IoError, paint.Status()});
                                     return false;
                                 },
                                 [this, &paint] {
                                     if (auto* doc = m_AssetTools.WorkingCopy(paint.Session().GetFile(), false))
                                         doc->Reset({}, {});
                                     paint.Cancel(m_ActiveScene.get());
                                     return true;
                                 }});
        if (panel.empty())
        {
            // A typed editor owns its live gesture and its save callback. The tools mirror it by path.
            std::set<std::filesystem::path> open {m_ActionMarkersPanel.GetFile(),
                                                  m_AudioAttenuationPanel.GetFile(),
                                                  m_AudioMixerPanel.GetFile(),
                                                  m_MusicSetPanel.GetFile(),
                                                  m_PhysicsMaterialPanel.GetFile(),
                                                  m_RenderTexturePanel.GetFile(),
                                                  m_Retarget.Path,
                                                  m_VolumePath};
            if (paint.IsActive())
                open.insert(paint.Session().GetFile());
            for (auto* window : AssetEditors())
                for (auto* tab : window->FileDocuments<AssetEditorDocument>())
                    open.insert(tab->GetFile());
            for (const auto& [file, doc] : m_AssetTools.Documents)
                if (doc.Dirty() && !open.count(file))
                    draft(file, "Asset", [this](const auto& path) { return m_AssetTools.WorkingCopy(path, false); });
        }
        else if (std::filesystem::u8path(panel).extension() == ".tileset")
        {
            auto file = std::filesystem::u8path(panel);
            if (auto* doc = m_AssetTools.WorkingCopy(file, false); doc && doc->Dirty())
                draft(file, "Tile set", [this](const auto& path) { return m_AssetTools.WorkingCopy(path, false); });
        }
        if (panel.empty() && LevelHistory().IsModified())
            documents.push_back({[this](AutosaveBatch& batch) {
                                     batch.push_back({m_ScenePath, "Scene", [restore = LevelHistory().EditedScene()] {
                                                          auto scene = CreateRef<Scene>();
                                                          restore(*scene);
                                                          return AutosaveText(SceneSerializer(scene).EncodeChecked());
                                                      }});
                                 },
                                 "Scene",
                                 {}});
        return documents;
    }

    void EditorLayer::ConfirmDocuments(std::string           what,
                                       std::function<void()> action,
                                       const std::string&    panel,
                                       bool                  closingPanel)
    {
        if (!m_Recovery.empty() || m_Question || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
            return Record(AssetError {AssetErrorCode::InvalidArgument, "Skipped " + what + ". A dialog is open."});
        ConfirmListed(DirtyDocuments(panel, closingPanel), std::move(what), std::move(action));
    }

    void
    EditorLayer::ConfirmListed(std::vector<DirtyDocument> documents, std::string what, std::function<void()> action)
    {
        // Use the same save/discard/cancel continuation for each open document. Neither Cancel nor
        // a failed save advances to the next prompt.
        for (auto it = documents.rbegin(); it != documents.rend(); ++it)
            action = [this, what, document = std::move(*it), next = std::move(action)]() mutable {
                m_PromptDocument = std::move(document);
                m_Unsaved.Request(true, what, std::move(next));
                m_UnsavedPromptRequested = true;
            };
        action();
    }

    void EditorLayer::ConfirmDiscard(std::string what, std::function<void()> action, bool allDocuments)
    {
        if (m_EditingPrefab && !allDocuments && !ShowLevel())
            return;
        // Play mode edits a copy; stopping restores the scene whose changes are at stake.
        if (m_Play.IsActive())
            StopPlay();
        if (allDocuments)
        {
            CommitSceneEdits();
            ConfirmDocuments(what, std::move(action), "");
            return;
        }
        auto next = [this, what, action = std::move(action)]() mutable {
            CommitSceneEdits();
            m_Unsaved.Request(m_History.IsModified(), what, std::move(action));
            m_UnsavedPromptRequested = m_Unsaved.Asking();
        };
        ConfirmDocuments(
            what,
            [this, what, next = std::move(next)]() mutable {
                ConfirmDocuments(what, std::move(next), PanelID::Timeline);
            },
            PanelID::Viewport);
    }

    void EditorLayer::DrawUnsavedPrompt()
    {
        if (m_UnsavedPromptRequested || (m_Unsaved.Asking() && !ImGui::IsPopupOpen("Unsaved Changes")))
        {
            ImGui::OpenPopup("Unsaved Changes");
            m_UnsavedPromptRequested = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
        if (!ImGui::BeginPopupModal("Unsaved Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
            return;
        const auto scene = m_ScenePath.empty() ? std::string("the untitled scene") : m_ScenePath.filename().u8string();
        const auto& name = m_PromptDocument.Save ? m_PromptDocument.Name : scene;
        ImGui::Text("Save changes to %s before %s?", name.c_str(), m_Unsaved.What().c_str());
        if (m_PromptDocument.RequireSave)
            ImGui::TextDisabled("Cancel to keep editing without saving.");
        else if (!m_PromptDocument.Save || m_PromptDocument.Discard)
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
        if (!m_PromptDocument.RequireSave)
        {
            ImGui::SameLine();
            if (ImGui::Button("Don't Save", button))
                choice = UnsavedChanges::Choice::Discard;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", button) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            choice = UnsavedChanges::Choice::Cancel;
        if (choice)
        {
            ImGui::CloseCurrentPopup();
            ResolveUnsaved(*choice);
        }
        ImGui::EndPopup();
    }

    void EditorLayer::ResolveUnsaved(UnsavedChanges::Choice choice)
    {
        auto document = std::exchange(m_PromptDocument, {});
        if (choice == UnsavedChanges::Choice::Discard &&
            (document.RequireSave || (document.Discard && !document.Discard())))
            choice = UnsavedChanges::Choice::Cancel;
        const bool saveLevel = std::exchange(m_SaveLevelAfterDocuments, false);
        m_Unsaved.Resolve(choice, [this, &document, saveLevel] {
            if (document.Save)
            {
                if (!document.Save())
                    return UnsavedChanges::SaveResult::Failed;
                if (!saveLevel)
                    return UnsavedChanges::SaveResult::Saved;
            }
            // SaveScene uses the level's own history and view even when a prefab is in front.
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
        DrawRecovery();
        DrawUnsavedPrompt();
    }
    void EditorLayer::OpenPhysicsMaterial(const std::filesystem::path& file)
    {
        OpenPanelDocument(m_PhysicsMaterialPanel, PanelID::PhysicsMaterial, file);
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

    std::pair<Vfx::MeshResolver, Vfx::SkeletonResolver> EditorLayer::ProjectMeshResolvers(bool import)
    {
        // The documents and thumbnails that compile with these end before the asset manager does.
        const auto load = [assets = m_Assets.get(), wanted = import ? m_VfxWanted : nullptr](AssetID id, auto type) {
            using T = typename decltype(type)::element_type;
            if (!assets)
                throw std::invalid_argument("No project is open");
            auto loaded = assets->Load<T>(id);
            if (const auto* error = std::get_if<AssetError>(&loaded))
            {
                if (wanted && id.IsValid() && !assets->GetRegistry()->Find(id, assets->GetTarget()))
                {
                    std::lock_guard lock(wanted->Mutex);
                    wanted->IDs.insert(id);
                }
                throw std::invalid_argument(error->Message);
            }
            return std::get<Ref<const T>>(loaded)->GetData();
        };
        return {[load](AssetID id) { return load(id, Ref<const MeshAsset>()); },
                [load](AssetID id) { return load(id, Ref<const SkeletonAsset>()); }};
    }

    void EditorLayer::RefreshVfxEditors(const ProductChangeSet* changes)
    {
        for (auto* system : m_VfxSystems.Documents())
        {
            system->SetEmitterResolver(ProjectEmitterResolver());
            auto [meshes, skeletons] = ProjectMeshResolvers(true);
            system->SetMeshResolvers(std::move(meshes), std::move(skeletons));
            system->RefreshAssets(changes);
        }
    }

    void EditorLayer::ImportVfxAssets()
    {
        if (!m_AssetImports)
            return;
        const auto  snapshot = m_AssetImports->GetSnapshot();
        const auto* status   = std::get_if<EditorAssetImportSnapshot>(&snapshot);
        if (!status || status->State == EditorAssetImportState::Building)
            return;
        std::set<AssetID> wanted;
        {
            std::lock_guard lock(m_VfxWanted->Mutex);
            wanted.swap(m_VfxWanted->IDs);
        }
        for (const auto id : wanted)
        {
            // A file that cannot be imported, or that does not hold this mesh, is not imported again until it changes.
            std::filesystem::file_time_type written {};
            for (const auto& choice : m_PropertiesPanel.AssetChoices())
                if (choice.ID.GetSourceID() == id.GetSourceID())
                {
                    std::error_code error;
                    written = std::filesystem::last_write_time(choice.SourcePath, error);
                    break;
                }
            const auto [asked, first] = m_VfxAsked.emplace(id, written);
            if (!first && asked->second == written)
                continue;
            asked->second = written;
            if (const auto required = m_SceneAssetImports.Require(*m_AssetImports, {id}); !required.Error.empty())
                CORE_WARN("A VFX system uses a mesh that is not there. {}", required.Error);
        }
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
            panel.SetPreferences(&m_Preferences);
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
                auto [meshes, skeletons] = ProjectMeshResolvers(true);
                panel.SetMeshResolvers(std::move(meshes), std::move(skeletons));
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
        if (!m_ActiveScene || !player || !player.HasComponent<VideoPlayerComponent>() || PlayingHere() || !m_Assets)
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
        m_PendingVideoTargets.Add(file, player.GetUUID(), component.Target, component.Clip);
        m_ContentBrowserPanel.Refresh();
    }

    void EditorLayer::AssignPendingVideoTargets()
    {
        if (!m_ActiveScene || PlayingHere() || m_PendingVideoTargets.Empty())
            return;
        // The assignment is one undoable step.
        if (m_PendingVideoTargets.Assign(
                *m_ActiveScene,
                [this](const std::filesystem::path& file) { return FindPublished(file, AssetType::Texture); }))
            m_History.Record(*m_ActiveScene);
    }
} // namespace Kans
