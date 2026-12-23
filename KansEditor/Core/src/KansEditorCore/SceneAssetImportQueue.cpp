#include "kspch.h"
#include "SceneAssetImportQueue.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Scene/SceneAssetReferences.h"

namespace Kans
{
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

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::CollectSources(EditorAssetImportService& service)
    {
        auto sources = service.GetSources();
        if (auto error = std::get_if<AssetError>(&sources))
        {
            if (error->Code == AssetErrorCode::Cancelled)
                return std::monostate {};
            return *error;
        }
        try
        {
            m_CollectPending = false;
            std::set<SourceAssetID> published;
            for (const auto& record : service.GetRuntimeAssetRegistry()->GetAllProducts())
                if (record.Target == EditorAssetTarget)
                    published.insert(record.Metadata.assetID.GetSourceID());
            for (const auto& source : std::get<std::vector<SourceAssetMetadata>>(sources))
            {
                Revision revision {source.FileSize, source.last_edit_time, source.Exists};
                auto [old, inserted] = m_Revisions.emplace(source.sourceAssetID, revision);
                if (!inserted && (old->second.Size != revision.Size || old->second.Time != revision.Time ||
                                  old->second.Exists != revision.Exists))
                {
                    m_AutoImported.erase(source.sourceAssetID);
                    old->second = revision;
                }
                if (source.Exists && !published.count(source.sourceAssetID) &&
                    (m_Referenced.count(source.sourceAssetID) || source.Path.GetPath().extension() == ".shaderprog") &&
                    m_AutoImported.insert(source.sourceAssetID).second)
                    if (std::find(m_AutoImports.begin(), m_AutoImports.end(), source.sourceAssetID) ==
                        m_AutoImports.end())
                        m_AutoImports.push_back(source.sourceAssetID);
            }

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

    std::variant<std::monostate, AssetError> SceneAssetImportQueue::StartNext(EditorAssetImportService& service)
    {
        if (m_CollectPending)
        {
            auto collected = CollectSources(service);
            if (auto error = std::get_if<AssetError>(&collected))
                return *error;
        }
        if (m_AutoImports.empty())
            return std::monostate {};
        auto snapshot = service.GetSnapshot();
        if (auto error = std::get_if<AssetError>(&snapshot))
            return *error;
        if (std::get<EditorAssetImportSnapshot>(snapshot).State == EditorAssetImportState::Building)
            return std::monostate {};
        // A prior root may have published a queued source as a dependency.
        std::set<SourceAssetID> published;
        for (const auto& record : service.GetRuntimeAssetRegistry()->GetAllProducts())
            if (record.Target == EditorAssetTarget)
                published.insert(record.Metadata.assetID.GetSourceID());
        while (!m_AutoImports.empty())
        {
            const auto source = m_AutoImports.front();
            m_AutoImports.pop_front();
            if (published.count(source))
                continue;
            AssetBuildOptions options;
            options.Target = EditorAssetTarget;
            return service.Start(source, options);
        }
        return std::monostate {};
    }
} // namespace Kans
