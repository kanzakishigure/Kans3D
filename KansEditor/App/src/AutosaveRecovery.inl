#include <iomanip>
#include <sstream>
#include "KansEditorCore/Animation/ControllerEditing.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "Panels/Sprite/SpriteDocument.h"

namespace Kans
{
    namespace
    {
        bool SeparateDocuments(const std::string& kind)
        {
            return kind == "Asset" || kind == "Timeline draft" || kind == "Material" || kind == "Effect" ||
                   kind == "Emitter" || kind == "Effect module" || kind == "UI" || kind == "UI style" ||
                   kind == "Sprite animation" || kind == "Sprites" || kind == "Sprite atlas" ||
                   kind == "String table" || kind == "Animator" || kind == "Ragdoll" || kind == "Audio event" ||
                   kind == "Parameter collection";
        }

        std::string RecoveryBaseline(const std::filesystem::path& file)
        {
            if (!std::filesystem::exists(file))
                return {};
            auto value = ReadProductFile(file);
            if (auto* error = std::get_if<AssetError>(&value))
                throw std::runtime_error(error->Message);
            const auto& bytes = std::get<std::vector<std::byte>>(value);
            return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }

        template<class T>
        T RecoveredValue(std::variant<T, AssetError> value)
        {
            if (auto* error = std::get_if<AssetError>(&value))
                throw std::runtime_error(error->Message);
            return std::get<T>(std::move(value));
        }
    } // namespace

    void EditorLayer::RecoverDocument(const AutosaveCopy& row)
    {
        const auto  text       = row.Read();
        const auto* bytes      = reinterpret_cast<const std::byte*>(text.data());
        const auto& file       = row.File;
        const auto& kind       = row.Kind;
        const bool  missing    = !file.empty() && !std::filesystem::exists(file);
        auto        bind       = [&](auto& panel, AssetDocument draft) {
            panel.m_Sources                       = &m_AssetTools;
            *m_AssetTools.WorkingCopy(file, true) = std::move(draft);
        };
        auto openValues = [&](auto& panel, const char* id, auto data) {
            auto draft = AssetDocuments::Recover(file, text);
            if (!missing && !panel.Open(file, true))
                throw std::runtime_error(panel.GetStatus());
            panel.m_File   = file;
            panel.m_Values = std::move(data);
            panel.m_Dirty  = true;
            bind(panel, std::move(draft));
            m_Panels.Open(id);
        };
        auto openDocument = [&](auto& panel, const char* id, auto data) {
            auto draft = AssetDocuments::Recover(file, text);
            if (missing)
            {
                panel.m_File   = file;
                panel.m_Opened = true;
                panel.m_Document.Reset(std::move(data), false);
            }
            else
            {
                if (!panel.Open(file, true))
                    throw std::runtime_error(panel.GetStatus());
                panel.m_Document.Commit(std::move(data));
            }
            bind(panel, std::move(draft));
            m_Panels.Open(id);
        };
        if (kind == "Prefab")
        {
            if (auto* existing = static_cast<PrefabDocument*>(m_Prefabs.Find(file)))
            {
                if (!existing->Load(&text))
                    throw std::runtime_error(m_SceneFileError);
                m_Prefabs.Focus(file);
                return;
            }
            auto doc = std::make_unique<PrefabDocument>(*this);
            doc->File = file;
            if (!doc->Load(&text))
                throw std::runtime_error(m_SceneFileError);
            m_Prefabs.Open(std::move(doc));
            return;
        }
        if (kind == "Scene")
        {
            auto       scene = RecoveredValue(SceneSerializer::DeserializeNodeChecked(YAML::Load(text)));
            Ref<Scene> original;
            if (!file.empty() && !missing)
            {
                auto loaded = SceneSerializer::DeserializeChecked(file);
                if (const auto* error = std::get_if<AssetError>(&loaded))
                    Record(AssetError {error->Code, "Cannot undo to the original scene. " + error->Message});
                else
                    original = std::get<Ref<Scene>>(std::move(loaded));
            }
            RecoveredValue(ActivateScene(scene, file));
            m_RecoveredScene = true;
            if (original)
            {
                m_History.Reset(*original);
                m_History.Record(*scene);
            }
            if (!m_History.IsModified())
                m_History.MarkRecovered();
            QueueMissingSceneAssets();
        }
        else if (kind == "Asset")
        {
            auto draft                            = AssetDocuments::Recover(file, text);
            *m_AssetTools.WorkingCopy(file, true) = std::move(draft);
            SourcePanel(file, false, "recover");
        }
        else if (kind == "Timeline draft")
        {
            auto draft                                = AssetDocuments::Recover(file, text);
            draft.HistoryLimit                        = TimelineAudioEditing::History::MaxSteps;
            *m_TimelinePanel.ToolDocument(file, true) = std::move(draft);
            m_TimelinePanel.RefreshPanel(file);
        }
        else if (kind == "Action markers")
            openDocument(m_ActionMarkersPanel, PanelID::ActionMarkers, DecodeActionNode(YAML::Load(text)));
        else if (kind == "Music set")
            openDocument(m_MusicSetPanel, PanelID::MusicSet, RecoveredValue(ParseMusicSet(text)));
        else if (kind == "Audio attenuation")
            openDocument(
                m_AudioAttenuationPanel, PanelID::AudioAttenuation, RecoveredValue(ParseAudioAttenuation(text)));
        else if (kind == "Physics material")
            openValues(m_PhysicsMaterialPanel, PanelID::PhysicsMaterial, DecodePhysicsMaterialNode(YAML::Load(text)));
        else if (kind == "Render texture")
            openValues(m_RenderTexturePanel, PanelID::RenderTexture, RecoveredValue(ParseRenderTexture(text)));
        else if (kind == "Material")
        {
            auto  draft         = AssetDocuments::Recover(file, text);
            auto& panel         = m_MaterialEditor.Open(file);
            panel.m_Document    = std::move(draft);
            panel.m_ParseFailed = false;
            panel.ApplySnapshot();
            panel.m_Status.clear();
        }
        else if (kind == "Parameter collection")
        {
            auto& panel             = m_MaterialParameterCollectionPanel;
            panel.m_Documents[file] = AssetDocuments::Recover(file, text);
            panel.m_File            = file;
            panel.RefreshPanel(file);
            m_Panels.Open(PanelID::MaterialParameterCollections);
        }
        else if (kind == "UI")
        {
            auto  data          = RecoveredValue(ParseUISource(bytes, text.size()));
            auto& panel         = *m_UIDesigner.Open(file);
            if (!missing && !panel.Open(file))
                throw std::runtime_error(panel.m_Status);
            panel.m_Loaded      = true;
            panel.m_Data        = std::move(data);
            panel.m_Resolution  = panel.m_Data.ReferenceResolution;
            panel.m_LayoutDirty = true;
            panel.TrackEdits(true);
            if (missing)
            {
                panel.m_UndoStack.clear();
                panel.m_SourceFile.Disk.clear();
            }
            panel.m_Status.clear();
        }
        else if (kind == "Sprite animation")
        {
            SpriteAnimation::Decode(text);
            OpenSprite(file);
            auto* doc = dynamic_cast<SpriteAnimationDocument*>(m_SpriteEditor.Find(file));
            if (!doc)
                throw std::runtime_error("Cannot open the sprite animation.");
            doc->Recover(text);
        }
        else if (kind == "Sprite atlas")
        {
            RecoveredValue(ParseSpriteAtlas(text));
            OpenSprite(file);
            auto* doc = dynamic_cast<SpriteAtlasDocument*>(m_SpriteEditor.Find(file));
            if (!doc)
                throw std::runtime_error("Cannot open the sprite atlas.");
            doc->Recover(text);
        }
        else if (kind == "Sprites")
        {
            OpenSprite(file);
            auto* doc = dynamic_cast<SpriteDocument*>(m_SpriteEditor.Find(file));
            if (!doc || !doc->Recover(text))
                throw std::runtime_error(doc ? doc->Error() : "Cannot open the picture.");
        }
        else if (kind == "UI style")
        {
            auto data = RecoveredValue(ParseUIStyle(bytes, text.size()));
            m_UIDesigner.OpenStyle(file);
            auto& panel = static_cast<UIStyleDocument&>(*m_UIDesigner.Styles().Find(file));
            if (!missing)
            {
                panel.Revert();
                if (!panel.m_Status.empty())
                    throw std::runtime_error(panel.m_Status);
            }
            else
                panel.m_SourceFile.Disk.clear();
            panel.m_Source.reset(data);
            panel.RestoreType();
            panel.Changed();
            if (missing)
                panel.m_Undo.clear();
            panel.m_Status.clear();
        }
        else if (kind == "String table")
        {
            auto data = RecoveredValue(ParseStringTable(bytes, text.size()));
            m_UIDesigner.OpenTable(file);
            auto& panel    = static_cast<StringTableDocument&>(*m_UIDesigner.Tables().Find(file));
            if (missing)
            {
                panel.m_SourceFile.Disk.clear();
                panel.m_Loaded = true;
                panel.m_Data   = std::move(data);
                panel.m_History.clear();
                panel.m_Index = 0;
                panel.m_Saved.reset();
                panel.m_FilterDirty = true;
                panel.Publish();
            }
            else
            {
                panel.Revert();
                if (!panel.m_Status.empty())
                    throw std::runtime_error(panel.m_Status);
                StringTableDocument::Change change;
                change.Previous    = std::make_shared<StringTable>(panel.m_Data);
                change.Replacement = std::make_shared<StringTable>(std::move(data));
                panel.Record(std::move(change));
            }
            panel.m_Status.clear();
        }
        else if (kind == "Animator")
        {
            auto  data   = DecodeControllerDraft(YAML::Load(text));
            auto& panel  = *m_Controllers.Open(file);
            panel.Finish();
            if (missing)
            {
                panel.m_Document.Reset({}, {});
                panel.m_Document.Current = ControllerSnapshot(data);
            }
            else
            {
                OpenControllerDocument(panel.m_Document, file);
                panel.m_Document.Commit(ControllerSnapshot(data));
            }
            panel.Restore();
            panel.m_Status.clear();
            panel.m_StatusError = false;
        }
        else if (kind == "Audio event")
        {
            auto  data  = RecoveredValue(ParseAudioEvent(text));
            auto& panel = *m_AudioEvents.Open(file);
            auto  draft = AssetDocuments::Recover(file, text);
            if (!missing)
            {
                if (!panel.Load(file))
                    throw std::runtime_error(panel.GetStatus());
                panel.GetDocument().Commit(std::move(data));
            }
            else
            {
                panel.AudioEventEditorPanel::m_File = file;
                panel.m_Opened                      = true;
                panel.GetDocument().Reset(std::move(data), false);
            }
            bind(panel, std::move(draft));
        }
        else if (kind == "Audio mixer")
        {
            auto  data  = RecoveredValue(ParseAudioBusLayout(text));
            auto& panel = m_AudioMixerPanel;
            if (file.empty() || missing)
            {
                panel.OpenUnsaved(std::move(data));
                panel.SetFile(file);
            }
            else
            {
                if (!panel.Load(file))
                    throw std::runtime_error(panel.GetStatus());
                if (auto error = panel.GetDocument().Commit(std::move(data)))
                    throw std::runtime_error(*error);
            }
            if (!file.empty())
                bind(panel, AssetDocuments::Recover(file, text));
            m_Panels.Open(PanelID::AudioMixer);
        }
        else if (kind == "Effect module")
        {
            auto  data  = Vfx::DecodeModule(YAML::Load(text));
            auto& panel = *m_VfxModules.Open(file);
            auto& doc   = panel.Document();
            if (missing)
            {
                doc.Reset(std::move(data), file);
                doc.MarkRecovered();
                panel.m_Loaded = true;
            }
            else
            {
                if (!panel.Load(file))
                    throw std::runtime_error(panel.Status());
                doc.Data() = std::move(data);
                doc.Commit();
                doc.ToolDocument().UserEdited = false;
            }
        }
        else if (kind == "Effect" || kind == "Emitter")
        {
            using VfxSystemEditing::Mode;
            const auto mode = kind == "Emitter" ? Mode::Emitter : Mode::System;
            auto  data  = mode == Mode::Emitter ? VfxSystemEditing::WrapEmitter(Vfx::DecodeEmitter(YAML::Load(text))) :
                                                  Vfx::DecodeSystem(YAML::Load(text));
            auto& panel = *m_VfxSystems.Open(file);
            auto& doc   = panel.Document();
            if (missing)
            {
                doc.Reset(std::move(data), file, mode);
                doc.MarkRecovered();
                panel.m_Loaded = true;
            }
            else
            {
                if (!panel.Load(file))
                    throw std::runtime_error(panel.Status());
                doc.Data() = std::move(data);
                doc.Commit();
                doc.ToolDocument().UserEdited = false;
            }
        }
        else if (kind == "Ragdoll")
        {
            auto  data    = DecodeRagdollNode(YAML::Load(text));
            auto  draft   = AssetDocuments::Recover(file, text);
            auto& panel   = *m_Ragdolls.Open(file);
            auto& session = panel.Session();
            if (missing)
            {
                session.Begin(file, std::move(data));
                session.MarkRecovered();
            }
            else
            {
                session.Begin(file, DecodeRagdollNode(YAML::Load(draft.Saved)));
                session.Change(data);
                session.Commit("Recover ragdoll");
            }
            bind(panel, std::move(draft));
        }
        else if (kind == "Volume")
        {
            auto data = RecoveredValue(ParseVolumeProfile(text));
            if (!missing && !LoadVolumeProfile(file))
                throw std::runtime_error(m_VolumeStatus);
            *m_AssetTools.WorkingCopy(file, true) = AssetDocuments::Recover(file, text);
            m_VolumePath      = file;
            m_VolumeProfile   = std::move(data);
            m_VolumeRecovered                     = missing;
            m_Panels.Open(PanelID::VolumeProfile);
        }
        else if (kind == "Retarget")
        {
            auto data = RecoveredValue(ParseRetargetProfile(text));
            if (!missing && !LoadRetarget(file))
                throw std::runtime_error(m_Retarget.Status);
            *m_AssetTools.WorkingCopy(file, true) = AssetDocuments::Recover(file, text);
            m_Retarget.Path    = file;
            m_Retarget.Profile = std::move(data);
            if (missing)
                m_SavedRetarget.reset();
            m_Panels.Open(PanelID::Retarget);
        }
        else if (kind == "Timeline")
        {
            auto       data  = DecodeTimelineNode(YAML::Load(text));
            auto&      panel = m_TimelinePanel;
            const auto id    = panel.FileID(file);
            if (panel.m_Dirty && panel.m_File != file)
            {
                size_t section = size_t(-1);
                for (size_t index = 0; id.IsValid() && index < panel.m_Data.Subsequences.size(); ++index)
                    if (panel.m_Data.Subsequences[index].Child == id)
                    {
                        section = index;
                        break;
                    }
                panel.Push(section, id);
                if (panel.m_File != file)
                    panel.Load(file);
            }
            else
                panel.Start(0, id, file);
            auto& doc = panel.m_History.Document;
            if (missing)
            {
                doc.Reset({}, {});
                doc.Current = TimelineImporter::SerializeSource(data);
            }
            else
            {
                if (!panel.m_Loaded)
                    throw std::runtime_error(panel.m_Status);
                doc.Reset(panel.m_Source.Text, TimelineSnapshot(panel.m_Source.Text));
                doc.Commit(TimelineImporter::SerializeSource(data));
            }
            panel.m_Loaded = true;
            panel.m_Status.clear();
            panel.RefreshPanel(file);
            m_Panels.Open(PanelID::Timeline);
        }
        else if (kind == "Import settings")
        {
            const YAML::Node node     = YAML::Load(text);
            auto             settings = node["Settings"].as<std::map<std::string, std::string>>();
            auto&            panel    = m_ProductImportPanel;
            if (!panel.m_Service)
                throw std::runtime_error("The project is unavailable.");
            if (panel.IsDirty())
                panel.Discard();
            if (missing)
            {
                // The importer already keeps missing selections alive for unsaved drafts.
                // Restore only that in-memory selection, never a database entry.
                const auto id     = SourceAssetID::FromString(node["Source"].as<std::string>());
                auto       source = std::find_if(panel.m_Sources.begin(), panel.m_Sources.end(), [&](const auto& item) {
                    return item.sourceAssetID == id;
                });
                if (source == panel.m_Sources.end())
                {
                    SourceAssetMetadata missing;
                    missing.sourceAssetID = id;
                    missing.Path    = AssetPath(file.lexically_relative(panel.m_Service->GetConfig().AssetDirectory));
                    missing.Missing = true;
                    if (!id.IsValid() || !missing.Path.IsValid())
                        throw std::runtime_error("Invalid import source.");
                    panel.m_Sources.push_back(std::move(missing));
                    source = std::prev(panel.m_Sources.end());
                }
                panel.Select(*source);
            }
            else
                panel.OpenWithFile(file);
            if (panel.SelectedFile() != file)
                throw std::runtime_error("The import source is unavailable.");
            panel.m_RecoveredDisk = RecoveryBaseline(std::filesystem::path(file) += ".kmeta");
            panel.m_Importer = node["Importer"].as<std::string>();
            auto&      draft = panel.GetDraft();
            const auto old   = draft.Settings();
            for (const auto& entry : old)
                draft.EraseRaw(entry.first);
            for (const auto& entry : settings)
                draft.SetRaw(entry.first, entry.second);
            m_Panels.Open(PanelID::AssetImporter);
        }
        else if (kind == "Cloth")
        {
            const YAML::Node node   = YAML::Load(text);
            auto             entity = m_ActiveScene->GetEntityByUUID(UUID(node["Entity"].as<uint64_t>()));
            if (!entity)
                throw std::runtime_error("Open the scene containing this cloth first.");
            auto& paint = m_ViewportPanel.GetClothPaint();
            auto       draft = AssetDocuments::Recover(file, YAML::Dump(node["Data"]));
            auto       data  = DecodeClothNode(node["Data"]);
            const auto asset = AssetID::FromString(node["Asset"].as<std::string>());
            if (missing)
            {
                paint.Begin(entity, asset, std::move(data), file);
                paint.Session().MarkRecovered();
            }
            else
            {
                paint.Begin(entity, asset, DecodeClothNode(YAML::Load(draft.Saved)), file);
                paint.Session().ApplySnapshot(std::move(data), false);
            }
            bind(paint, std::move(draft));
        }
        else if (kind == "Project settings")
        {
            std::istringstream input(text);
            auto               data  = RecoveredValue(ReadProjectSource(file, input));
            auto&              panel = m_ProjectSettingsPanel;
            panel.m_RecoveredDisk    = RecoveryBaseline(file);
            if (auto error = panel.m_Physics.Apply(data.Physics))
                throw std::runtime_error(*error);
            auto audio                     = panel.m_Audio.Get();
            audio.HRTF                     = data.AudioHRTF;
            audio.DefaultSpatializer       = data.DefaultAudioSpatializer;
            audio.DefaultOcclusion         = data.DefaultAudioOcclusion;
            audio.MaxOcclusionRaysPerFrame = data.MaxOcclusionRaysPerFrame;
            audio.OcclusionStaleFrames     = data.OcclusionStaleFrames;
            if (auto error = panel.m_Audio.Apply(audio, panel.m_Engine, panel.m_Assets))
                throw std::runtime_error(*error);
            panel.m_AlwaysInclude = data.AlwaysInclude;
            panel.m_ExportKeyId   = data.ExportKeyId;
            panel.m_EngineVersion    = data.SavedEngineVersion;
            panel.m_EngineBuild      = data.SavedEngineBuild;
            panel.m_HasEngineVersion = data.HasEngineVersion;
            panel.m_HasEngineBuild   = data.HasEngineBuild;
            panel.m_ExportPending = true;
            panel.m_UIStyles = data.UIStyles;
            SetProjectUIStyles(data.UIStyles);
            KansFileSystem::SetProjectMeshLodSettings(data.MeshLod);
            KansFileSystem::SetProjectTextureStreamingSettings(data.TextureStreaming);
            panel.m_GameResolution = data.GameResolution;
            panel.m_WindowMode     = int(data.WindowMode);
            panel.m_RenderPending = panel.m_GamePending = true;
            panel.m_SavePending                         = false;
            m_Panels.Open(PanelID::ProjectSettings);
        }
        else
            throw std::runtime_error("Unknown document type: " + kind);
    }

    void EditorLayer::ShowAutosaves()
    {
        if (!m_Autosave || m_SceneOpen.IsOpening() || m_OpeningScene || !m_Recovery.empty() || m_Question ||
            m_SceneFileDialog.IsOpen() || m_Unsaved.Asking() || m_Unsaved.WaitingForSaveAs())
            return Record(
                AssetError {AssetErrorCode::InvalidArgument, "Finish the current operation before recovery."});
        try
        {
            auto                                                             rows = m_Autosave->List();
            std::map<std::pair<std::filesystem::path, std::string>, int64_t> latest;
            for (auto& row : rows)
            {
                latest.emplace(std::make_pair(row.File, row.Kind), row.Time);
                row.Selected = false;
            }
            std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
                return latest.at({a.File, a.Kind}) > latest.at({b.File, b.Kind});
            });
            if (rows.empty())
                return Record(AssetError {AssetErrorCode::NotFound, "There are no autosaves for this project."});
            m_Recovery = std::move(rows);
        }
        catch (const std::exception& error)
        {
            Record(AssetError {AssetErrorCode::IoError, error.what()});
        }
    }

    void EditorLayer::ResolveRecovery(bool recover)
    {
        auto rows = std::exchange(m_Recovery, {});
        if (m_StartupRecovery || !recover)
            return ApplyRecovery(std::move(rows), recover);
        std::vector<DirtyDocument> conflicts;
        for (auto& document : DirtyDocuments())
        {
            AutosaveBatch batch;
            document.Capture(batch);
            const auto replaced = [&](const AutosaveSource& source) {
                return std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
                    if (!row.Selected)
                        return false;
                    if (row.Kind == "Scene" && (source.Kind == "Timeline" || source.Kind == "Cloth"))
                        return true;
                    if (row.Kind == "Asset" || source.Kind == "Asset" || row.Kind == "Timeline draft" ||
                        source.Kind == "Timeline draft")
                        return SameEditorSource(row.File, source.File);
                    if (row.Kind != source.Kind)
                        return false;
                    return !SeparateDocuments(row.Kind) || SameEditorSource(row.File, source.File);
                });
            };
            if (std::any_of(batch.begin(), batch.end(), replaced))
                conflicts.push_back(std::move(document));
        }
        ConfirmListed(std::move(conflicts), "recovering an autosave", [this, rows = std::move(rows)]() mutable {
            ApplyRecovery(std::move(rows), true);
        });
    }

    void EditorLayer::ApplyRecovery(std::vector<AutosaveCopy> rows, bool recover)
    {
        const bool startup = m_StartupRecovery;
        // Both the recovered level and the startup scene replace the level's state.
        if (startup && !SwitchSceneTab({}))
            return;
        auto report = [this](const std::string& message) { Record(AssetError {AssetErrorCode::IoError, message}); };
        try
        {
            if (startup && recover)
                m_Autosave->BeginRecovery();
        }
        catch (const std::exception& error)
        {
            report(error.what());
            recover = false;
        }
        // Timeline parents must open before their children even if a child was edited last.
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.Depth < b.Depth; });
        bool sceneRecovered = false;
        for (bool scenes : {true, false})
        {
            if (recover)
                for (const auto& row : rows)
                {
                    if (!row.Selected || !row.Error.empty() || (row.Kind == "Scene") != scenes)
                        continue;
                    try
                    {
                        RecoverDocument(row);
                        if (startup)
                            m_Autosave->KeepRecovered(row);
                        sceneRecovered |= scenes;
                    }
                    catch (const std::exception& error)
                    {
                        report("Cannot recover " + row.File.filename().u8string() + " (" + row.Kind +
                               "): " + error.what());
                    }
                }
            if (scenes && startup && !sceneRecovered)
                LoadStartupScene();
        }
        if (startup)
        {
            m_StartupRecovery = false;
            SyncSceneTab();
            try
            {
                m_Autosave->FinishRecovery();
            }
            catch (const std::exception& error)
            {
                report(error.what());
            }
        }
    }

    void EditorLayer::DrawRecovery()
    {
        if (m_Recovery.empty())
            return;
        const char* title = m_StartupRecovery ? "Recover unsaved changes" : "Recover Autosave";
        if (!ImGui::IsPopupOpen(title))
            ImGui::OpenPopup(title);
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, {.5f, .5f});
        ImGui::SetNextWindowSize({std::clamp(EditorTheme::Px(850), 0.0f, viewport->WorkSize.x * .95f), 0});
        if (!ImGui::BeginPopupModal(
                title, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize))
            return;
        if (m_StartupRecovery)
        {
            ImGui::TextWrapped("The editor did not close properly. These changes were not saved:");
            if (m_Autosave->Interrupted)
                ImGui::TextWrapped("The editor stopped during recovery. Select the files you want to try again.");
        }
        ImGui::Spacing();
        const float height = std::clamp(
            ImGui::GetFrameHeightWithSpacing() * float(m_Recovery.size() + 2), 0.0f, viewport->WorkSize.y * .6f);
        if (ImGui::BeginTable("Copies",
                              5,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_SizingStretchProp,
                              {0, height}))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2);
            ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthStretch, 1.25f);
            ImGui::TableSetupColumn("Folder", ImGuiTableColumnFlags_WidthStretch, 1.5f);
            ImGui::TableSetupColumn(
                "Time", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("2000-00-00 00:00:00").x);
            ImGui::TableSetupColumn("Original", ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableHeadersRow();
            for (auto& row : m_Recovery)
            {
                ImGui::PushID(&row);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::BeginDisabled(!row.Error.empty());
                if (ImGui::Checkbox("##recover", &row.Selected) && row.Selected)
                    for (auto& other : m_Recovery)
                        if (&other != &row &&
                            ((other.Kind == row.Kind && !SeparateDocuments(row.Kind) && row.Kind != "Timeline") ||
                             (other.File == row.File &&
                              (other.Kind == row.Kind || other.Kind == "Asset" || row.Kind == "Asset" ||
                               other.Kind == "Timeline draft" || row.Kind == "Timeline draft"))))
                            other.Selected = false;
                ImGui::EndDisabled();
                ImGui::SameLine();
                const auto name = !row.File.empty()  ? row.File.filename().u8string() :
                                  !row.Error.empty() ? row.Path.filename().u8string() :
                                                       std::string("Untitled");
                ImGui::TextUnformatted(name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.Kind.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(
                    row.File.parent_path().lexically_relative(m_ProjectFile.parent_path()).generic_u8string().c_str());
                ImGui::TableNextColumn();
                const std::time_t time = row.Time / 1000000;
                if (const auto* local = std::localtime(&time))
                {
                    char stamp[32] {};
                    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", local);
                    ImGui::TextUnformatted(stamp);
                }
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s",
                                   !row.Error.empty() ? row.Error.c_str() :
                                   row.Changed        ? "Changed on disk" :
                                   row.Missing        ? "File missing" :
                                                        "");
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::TextDisabled("Recovery opens unsaved edits. Use Revert to read the original if Undo is unavailable.");
        ImGui::Spacing();
        const ImVec2 size {EditorTheme::Px(145), 0};
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Colors().Accent);
        const bool yes = ImGui::Button("Recover", size);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        const bool no = ImGui::Button("Don't Recover", size);
        if (yes || no)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (yes || no)
            ResolveRecovery(yes);
    }
} // namespace Kans
