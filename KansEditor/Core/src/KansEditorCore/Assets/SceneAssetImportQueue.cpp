#include "kspch.h"
#include "SceneAssetImportQueue.h"
#include "KansEditorCore/UI/SourceBuild.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"

#include "Kans3D/Project/ScriptPaths.h"

namespace Kans
{
    namespace
    {
        // The file a source had: a deleted file can leave its sidecar behind, in a project that never saw the file.
        std::optional<std::string> DeletedFile(const std::filesystem::path& root, SourceAssetID source)
        {
            std::error_code error;
            for (std::filesystem::recursive_directory_iterator file(root, error), end; !error && file != end;
                 file.increment(error))
            {
                if (file->path().extension() != ".kmeta")
                    continue;
                auto path = file->path();
                path.replace_extension();
                const auto logical  = path.lexically_relative(root).generic_u8string();
                const auto metadata = SourceAssetMetaSerializer::Load(
                    file->path(), AssetPath(std::filesystem::u8path(logical)));
                if (const auto* data = std::get_if<SourceAssetMetadata>(&metadata); data && data->sourceAssetID == source)
                    return logical;
            }
            return {};
        }
    } // namespace

    SceneAssetImportQueue::~SceneAssetImportQueue()
    {
        if (m_ProjectRead)
            m_ProjectRead->Cancel = true; // The future waits for the scene being read.
    }

    std::variant<std::monostate, AssetError>
    SceneAssetImportQueue::StartStartupSweep(EditorAssetImportService& service, AssetBuildOptions options, bool pictures)
    {
        // During import Collect can only capture scene references. Match script roots
        // while the scanned database is still available, before handing it to the worker.
        if (!service.GetConfig().ScriptFolders.empty())
        {
            auto matched = Rematch(service);
            if (auto* error = std::get_if<AssetError>(&matched))
                return *error;
        }
        return service.StartOutdated(std::move(options), pictures);
    }

    void SceneAssetImportQueue::CollectProject(const EditorAssetImportService& service)
    {
        if (m_ProjectRead)
            m_ProjectRead->Cancel = true;
        m_ProjectRead          = std::make_unique<ProjectRead>();
        m_ProjectRead->Sources = std::async(
            std::launch::async, [root = service.GetConfig().AssetDirectory, &cancel = m_ProjectRead->Cancel] {
                std::set<SourceAssetID> sources;
                std::error_code         error;
                for (std::filesystem::recursive_directory_iterator file(root, error), end; !error && file != end;
                     file.increment(error))
                {
                    if (cancel)
                        break;
                    if (file->path().extension() != ".kans" || !file->is_regular_file())
                        continue;
                    const auto document = SceneSerializer::ReadChecked(file->path());
                    if (const auto* failure = std::get_if<AssetError>(&document))
                    {
                        CORE_WARN("Assets of scene {} are not imported ahead: {}",
                                  file->path().filename().u8string(),
                                  failure->Message);
                        continue;
                    }
                    for (auto id : CollectSceneAssetReferences(*std::get<std::shared_ptr<const YAML::Node>>(document)))
                        sources.insert(id.GetSourceID());
                }
                if (error)
                    CORE_WARN("Cannot list the scenes of the project: {}", error.message());
                return sources;
            });
    }

    void SceneAssetImportQueue::RecordOutcome(const EditorAssetImportSnapshot& snapshot)
    {
        if (!m_Started.IsValid() || snapshot.State == EditorAssetImportState::Building)
            return;
        const auto source  = std::exchange(m_Started, SourceAssetID {});
        const auto request = std::exchange(m_StartedRequest, {});
        if (snapshot.Session != m_StartedSession)
            return;
        if (snapshot.State == EditorAssetImportState::Cancelled)
        {
            m_Failures[source] = "the import was cancelled";
            if (!request.empty())
                m_Requests.clear();
        }
        else if (snapshot.State == EditorAssetImportState::Failed)
        {
            m_Failures[source] = snapshot.Error ? snapshot.Error->Message : "the import failed";
            if (!request.empty())
                m_RequestErrors[request] = m_Failures[source];
        }
    }

    SceneAssetImportQueue::Requirement SceneAssetImportQueue::Require(EditorAssetImportService&   service,
                                                                      const std::vector<AssetID>& missing)
    {
        const auto result   = service.GetSnapshot();
        const auto* snapshot = std::get_if<EditorAssetImportSnapshot>(&result);
        if (!snapshot)
            return {0, std::get<AssetError>(result).Message};
        if (snapshot->State == EditorAssetImportState::Building)
            return {float(snapshot->ItemFraction.value_or(0)), {}};
        RecordOutcome(*snapshot);
        if (auto collected = CollectSources(service); const auto* error = std::get_if<AssetError>(&collected))
            return {0, error->Message};
        std::vector<SourceAssetID> wanted;
        for (auto id : missing)
        {
            const auto source = id.GetSourceID();
            const auto found  = m_Sources.find(source);
            if (found == m_Sources.end())
            {
                const auto deleted = DeletedFile(service.GetConfig().AssetDirectory, source);
                return {0,
                        "Missing asset " + id.ToString() + ": " +
                            (deleted ? "the file " + *deleted + " does not exist" : "no file of the project has it")};
            }
            const auto path = found->second.Path.ToString();
            if (!found->second.Exists)
                return {0, "Missing asset " + id.ToString() + ": the file " + path + " does not exist"};
            if (const auto failure = m_Failures.find(source); failure != m_Failures.end())
            {
                // Told once: the next request tries again.
                const auto reason = std::move(failure->second);
                m_Failures.erase(failure);
                return {0, "Cannot import " + path + ": " + reason};
            }
            if (m_Published.count(source))
                return {0, "Missing asset " + id.ToString() + ": " + path + " does not contain it"};
            if (std::find(wanted.begin(), wanted.end(), source) == wanted.end())
                wanted.push_back(source);
        }
        for (auto source = wanted.rbegin(); source != wanted.rend(); ++source)
        {
            m_AutoImports.erase(std::remove(m_AutoImports.begin(), m_AutoImports.end(), *source), m_AutoImports.end());
            m_AutoImports.push_front(*source);
            m_AutoImported.insert(*source);
        }
        return {};
    }

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::Collect(EditorAssetImportService& service,
                                                                            const Scene&              scene)
    {
        try
        {
            std::set<SourceAssetID> referenced;
            for (auto id : CollectSceneAssetReferences(scene))
                referenced.insert(id.GetSourceID());
            m_LightTextures.clear();
            auto entities = scene.GetRootEntities();
            while (!entities.empty())
            {
                auto entity = entities.back();
                entities.pop_back();
                auto children = scene.GetChildren(entity);
                entities.insert(entities.end(), children.begin(), children.end());
                auto remember = [&](AssetID id) {
                    if (id.IsValid())
                        m_LightTextures.emplace(id, entity.GetComponent<TagComponent>().Tag);
                };
                if (entity.HasComponent<SpotLightComponent>())
                    remember(entity.GetComponent<SpotLightComponent>().Cookie);
                if (entity.HasComponent<Light2DComponent>())
                    remember(entity.GetComponent<Light2DComponent>().Sprite);
                if (entity.HasComponent<AreaLightComponent>())
                    remember(entity.GetComponent<AreaLightComponent>().SourceTexture);
            }
            m_Referenced     = std::move(referenced);
            m_CollectPending = true;
            return CollectSources(service);
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::Rematch(EditorAssetImportService& service)
    {
        m_CollectPending = true;
        return CollectSources(service);
    }

    SceneAssetImportQueue::StartupIndex::StartupIndex(const AssetRegistry& registry,
                                                      const std::vector<SourceAssetMetadata>& sources)
    {
        registry.ForEachProduct(EditorAssetTarget, [&](const auto& record) {
            Published.insert(record.Metadata.assetID.GetSourceID());
        });
        for (const auto& source : sources)
        {
            const auto id = source.sourceAssetID;
            Sources.emplace(id, source);
            Revisions.emplace(id, Revision {source.FileSize, source.last_edit_time, source.Exists});
            if (source.Exists && !Published.count(id))
                Unpublished.push_back(id);
        }
    }

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::CollectSources(EditorAssetImportService& service)
    {
        auto ready = std::move(m_StartupIndex);
        std::vector<SourceAssetMetadata> sources;
        if (!ready)
        {
            auto result = service.GetSources();
            if (auto error = std::get_if<AssetError>(&result))
            {
                if (error->Code == AssetErrorCode::Cancelled)
                    return std::monostate {};
                return *error;
            }
            sources = std::get<std::vector<SourceAssetMetadata>>(std::move(result));
        }
        try
        {
            m_CollectPending = false;
            if (ready)
            {
                m_Published = std::move(ready->Published);
                m_Sources   = std::move(ready->Sources);
                for (const auto& [id, old] : m_Revisions)
                    if (auto found = ready->Revisions.find(id); found != ready->Revisions.end() &&
                        (old.Size != found->second.Size || old.Time != found->second.Time ||
                         old.Exists != found->second.Exists))
                    {
                        m_AutoImported.erase(id);
                        m_Failures.erase(id);
                    }
                m_Revisions = std::move(ready->Revisions);
            }
            else
            {
                m_Sources.clear();
                m_Published.clear();
                service.GetRuntimeAssetRegistry()->ForEachProduct(EditorAssetTarget, [&](const auto& record) {
                    m_Published.insert(record.Metadata.assetID.GetSourceID());
                });
            }
            ScriptPathIndex                 paths(service.GetConfig());
            std::optional<ImporterRegistry> importers;
            if (!service.GetConfig().ScriptFolders.empty())
            {
                auto registry = service.CreateImporters();
                if (auto* error = std::get_if<AssetError>(&registry))
                    return *error;
                importers.emplace(std::get<ImporterRegistry>(std::move(registry)));
            }
            m_Included.clear();
            std::set<SourceAssetID> queued(m_AutoImports.begin(), m_AutoImports.end());
            auto match = [&](const SourceAssetMetadata& source) {
                // A sprite keeps its picture ID, so the scene has no direct reference to its atlas.
                if (source.Exists && !m_Published.count(source.sourceAssetID) &&
                    (source.Path.GetPath().extension() == ".katlas" ||
                     (importers && EditorAssetImportService::CanImport(*importers, source) &&
                      !paths.Path(source, {}).empty())))
                    m_Included.insert(source.sourceAssetID);
                if (source.Exists && !m_Published.count(source.sourceAssetID) &&
                    (m_Referenced.count(source.sourceAssetID) || m_Included.count(source.sourceAssetID) ||
                     m_ProjectReferenced.count(source.sourceAssetID) ||
                     source.Path.GetPath().extension() == ".shaderprog") &&
                    m_AutoImported.insert(source.sourceAssetID).second && !queued.count(source.sourceAssetID))
                    m_AutoImports.push_back(source.sourceAssetID);
            };
            if (ready)
            {
                // Scene and explicit requests may have changed while the worker built the index.
                for (auto id : ready->Unpublished)
                    match(m_Sources.at(id));
            }
            else
                for (auto& source : sources)
                {
                    Revision revision {source.FileSize, source.last_edit_time, source.Exists};
                    auto [old, inserted] = m_Revisions.emplace(source.sourceAssetID, revision);
                    if (!inserted && (old->second.Size != revision.Size || old->second.Time != revision.Time ||
                                      old->second.Exists != revision.Exists))
                    {
                        m_AutoImported.erase(source.sourceAssetID);
                        m_Failures.erase(source.sourceAssetID);
                        old->second = revision;
                    }
                    match(source);
                    m_Sources.emplace(source.sourceAssetID, std::move(source));
                }
            // The scene the user looks at comes first, the other scenes of the project after it.
            std::stable_partition(m_AutoImports.begin(), m_AutoImports.end(), [this](SourceAssetID source) {
                return m_Referenced.count(source) || !m_ProjectReferenced.count(source);
            });

            // GetSources defers this pass while a worker owns the project. A sweep
            // can also discover new dependencies that still need their own build.
            auto snapshot = service.GetSnapshot();
            if (auto error = std::get_if<AssetError>(&snapshot))
                return *error;
            auto state = std::get<EditorAssetImportSnapshot>(snapshot).State;
            if (Empty() && (state == EditorAssetImportState::Succeeded || state == EditorAssetImportState::Failed))
                for (const auto& [id, name] : m_LightTextures)
                    if (!service.GetRuntimeAssetRegistry()->Find(id, EditorAssetTarget) &&
                        m_ReportedTextures.insert(id).second)
                        CORE_WARN("Missing light texture {} on entity '{}'", id.ToString(), name);
            return std::monostate {};
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::InvalidData, error.what()};
        }
    }

    std::set<SourceAssetID> SceneAssetImportQueue::Expected(const EditorAssetImportService& service)
    {
        std::set<SourceAssetID> sources(m_AutoImports.begin(), m_AutoImports.end());
        if (m_Started.IsValid())
            sources.insert(m_Started);
        // References that were not matched against the sources yet: an import runs.
        if (m_CollectPending)
            for (auto source : m_Referenced)
                if (!m_Published.count(source) && !m_Failures.count(source) && !m_AutoImported.count(source))
                    sources.insert(source);
        if (m_MatchedRequests != m_Requests)
        {
            m_MatchedRequests = m_Requests;
            m_RequestSources.clear();
            for (const auto& [id, source] : m_Sources)
                if (!m_Requests.empty() && Requested(service.ResolveSourcePath(source.Path)))
                    m_RequestSources.insert(id);
        }
        sources.insert(m_RequestSources.begin(), m_RequestSources.end());
        return sources;
    }

    size_t SceneAssetImportQueue::PendingOfScene(const EditorAssetImportService& service)
    {
        const auto expected = Expected(service);
        return size_t(std::count_if(expected.begin(), expected.end(), [this](SourceAssetID source) {
            return m_Referenced.count(source) || m_Included.count(source);
        }));
    }

    void SceneAssetImportQueue::UpdateBackground(const AssetFolderWatch::Change& change)
    {
        for (const auto& path : change.Removed)
            m_Background.erase(CanonicalFile(path));
        for (const auto& [path, stamp] : change.Modified)
            if (auto found = m_Background.find(CanonicalFile(path)); found != m_Background.end())
                found->second = stamp;
    }

    void SceneAssetImportQueue::Background(const std::vector<std::filesystem::path>& files)
    {
        for (const auto& file : files)
            if (!Requested(file))
                if (const auto stamp = AssetFolderWatch::Revision(file))
                    m_Background.insert_or_assign(CanonicalFile(file), *stamp);
    }

    void SceneAssetImportQueue::Request(const std::vector<std::filesystem::path>& files)
    {
        for (const auto& file : files)
            if (!Requested(file))
            {
                m_Requests.push_back(CanonicalFile(file));
                m_Background.erase(m_Requests.back());
                m_RequestErrors.erase(m_Requests.back());
            }
    }

    AssetChoiceImport::State SceneAssetImportQueue::StateOf(const EditorAssetImportService& service,
                                                            const std::filesystem::path&    file) const
    {
        AssetChoiceImport::State state;
        state.Waiting = std::find(m_Requests.begin(), m_Requests.end(), file) != m_Requests.end();
        if (!state.Waiting && file == m_StartedRequest)
        {
            const auto snapshot = service.GetSnapshot();
            if (const auto* running = std::get_if<EditorAssetImportSnapshot>(&snapshot))
                state.Fraction = float(running->ItemFraction.value_or(0));
        }
        if (const auto error = m_RequestErrors.find(file); error != m_RequestErrors.end())
            state.Error = error->second;
        return state;
    }

    bool SceneAssetImportQueue::Requested(const std::filesystem::path& file) const
    {
        return std::find(m_Requests.begin(), m_Requests.end(), CanonicalFile(file)) != m_Requests.end();
    }

    void SceneAssetImportQueue::Started(const EditorAssetImportService& service, SourceAssetID source)
    {
        const auto running = service.GetSnapshot();
        m_Started          = source;
        m_StartedSession   = std::get<EditorAssetImportSnapshot>(running).Session;
        m_Failures.erase(source);
    }

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::StartRequest(EditorAssetImportService& service)
    {
        const auto file = std::move(m_Requests.front());
        m_Requests.pop_front();
        const auto source = FindSource(service, file);
        if (auto* error = std::get_if<AssetError>(&source))
        {
            m_RequestErrors[file] = error->Message;
            return *error;
        }
        const auto& metadata = std::get<SourceAssetMetadata>(source);
        if (Intercept && Intercept(metadata))
            return std::monostate {};
        AssetBuildOptions options;
        options.Target = EditorAssetTarget;
        options.VerifyProducts = true;
        auto started   = service.Start(metadata.sourceAssetID, options);
        if (auto* error = std::get_if<AssetError>(&started))
            m_RequestErrors[file] = error->Message;
        else
        {
            Started(service, metadata.sourceAssetID);
            m_StartedRequest = file;
        }
        return started;
    }

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::StartNext(EditorAssetImportService& service)
    {
        if (m_ProjectRead && m_ProjectRead->Sources.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            m_ProjectReferenced = m_ProjectRead->Sources.get();
            m_ProjectRead.reset();
            m_CollectPending = true;
        }
        auto snapshot = service.GetSnapshot();
        if (auto error = std::get_if<AssetError>(&snapshot))
            return *error;
        RecordOutcome(std::get<EditorAssetImportSnapshot>(snapshot));
        if (!m_Requests.empty() && std::get<EditorAssetImportSnapshot>(snapshot).State != EditorAssetImportState::Building)
            return StartRequest(service);
        if (m_CollectPending)
        {
            auto collected = CollectSources(service);
            if (auto error = std::get_if<AssetError>(&collected))
                return *error;
        }
        if (m_AutoImports.empty() && (m_Background.empty() || m_ProjectRead))
            return std::monostate {};
        if (std::get<EditorAssetImportSnapshot>(snapshot).State == EditorAssetImportState::Building)
            return std::monostate {};
        // A prior root may have published a queued source as a dependency.
        std::set<SourceAssetID> published;
        service.GetRuntimeAssetRegistry()->ForEachProduct(EditorAssetTarget, [&](const auto& record) {
            published.insert(record.Metadata.assetID.GetSourceID());
        });
        for (auto it = m_Background.begin(); m_AutoImports.empty() && !m_ProjectRead && it != m_Background.end();)
        {
            if (AssetFolderWatch::Revision(it->first) != it->second)
            {
                ++it; // The watch will report the settled revision.
                continue;
            }
            const auto file = it->first;
            it              = m_Background.erase(it);
            auto source     = FindSource(service, file);
            if (auto* error = std::get_if<AssetError>(&source))
                return *error;
            const auto id = std::get<SourceAssetMetadata>(source).sourceAssetID;
            if (!published.count(id) && m_AutoImported.insert(id).second)
                m_AutoImports.push_back(id);
        }
        while (!m_AutoImports.empty())
        {
            const auto id = m_AutoImports.front();
            m_AutoImports.pop_front();
            if (published.count(id))
                continue;
            AssetBuildOptions options;
            options.Target = EditorAssetTarget;
            auto started   = service.Start(id, options);
            if (const auto* error = std::get_if<AssetError>(&started))
                m_Failures[id] = error->Message;
            else
                Started(service, id);
            return started;
        }
        return std::monostate {};
    }
} // namespace Kans
