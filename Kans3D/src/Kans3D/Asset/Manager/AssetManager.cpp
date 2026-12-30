#include "kspch.h"
#include "AssetManager.h"
#include "Kans3D/Animation/SpriteAnimation.h"
#include "Kans3D/Asset/NaturalLess.h"
#include "Kans3D/Asset/Product/MeshProduct.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/MeshData.h"
#include "Kans3D/Asset/Runtime/ModelData.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"

namespace Kans
{
    thread_local AssetRequestScope* AssetRequestScope::s_Current = nullptr;

    AssetRequestScope::AssetRequestScope(const AssetManager* manager, AssetLoadRequests& requests) :
        m_Manager(manager), m_Requests(requests), m_Previous(s_Current)
    {
        s_Current = this;
    }

    AssetRequestScope::~AssetRequestScope() { s_Current = m_Previous; }

    void AssetManager::RecordLoadIssue(AssetID id, AssetType type, const std::optional<AssetError>& error) const
    {
        const auto* scope = AssetRequestScope::s_Current;
        if (!scope || scope->m_Manager != this || HandlesDamage(error))
            return;
        if (error)
            scope->m_Requests.Items.insert_or_assign(std::pair(id, type), error);
        else
            scope->m_Requests.Items.try_emplace(std::pair(id, type));
    }

    void AssetManager::RefreshLoadRequests(AssetLoadRequests& requests) const
    {
        if (requests.Items.empty())
            return;
        std::lock_guard lock(m_Mutex);
        for (auto it = requests.Items.begin(); it != requests.Items.end();)
        {
            const auto& [id, type] = it->first;
            const auto found       = m_Entries.find(id);
            if (found == m_Entries.end() ||
                (found->second.Type == type &&
                 (found->second.State == AssetLoadState::Ready || HandlesDamage(found->second.Error))))
                it = requests.Items.erase(it);
            else
            {
                if (found->second.Type == type)
                    it->second = IsExpected(id, found->second) ? std::nullopt : found->second.Error;
                else if (!it->second)
                    it->second = AssetError {AssetErrorCode::InvalidArgument, "Asset type changed while loading"};
                ++it;
            }
        }
    }

    void AssetManager::RequestProducts(const std::vector<AssetID>& ids)
    {
        KANS_PROFILE_SCOPE("Queue scene product dependencies");
        const auto                                 registry = GetRegistry();
        std::unordered_set<AssetID>                seen;
        std::vector<AssetID>                       models, meshes;
        std::vector<std::pair<AssetID, AssetType>> renderResources, resources;
        const auto collect = [&](const auto& self, AssetID id, bool dependency) -> void {
            if (!seen.insert(id).second || IsStandardShader(id))
                return;
            const auto record = registry->Find(id, m_Target);
            if (!record)
            {
                // Roots can also be legacy part IDs. Their typed callers resolve these
                // after the Model product has been loaded.
                if (dependency && !IsBuiltinAsset(id))
                    resources.emplace_back(id, AssetType::None);
                return;
            }
            const auto type = record->Metadata.Type;
            if (type == AssetType::Model)
                models.push_back(id);
            else if (type == AssetType::StaticMesh)
                meshes.push_back(id);
            else if (m_Loaders.Find(type))
            {
                auto& group = type == AssetType::Material || type == AssetType::Shader || type == AssetType::Texture ?
                                  renderResources :
                                  resources;
                group.emplace_back(id, type);
            }
            for (auto child : record->Metadata.Dependencies)
                self(self, child, true);
        };
        for (auto id : ids)
            collect(collect, id, false);

        // Models and meshes unlock expansion. Follow them with material inputs
        // before animation and audio products so a renderer can use that geometry.
        for (auto id : models)
            RequestUntyped(id, AssetType::Model);
        for (auto id : meshes)
            RequestUntyped(id, AssetType::StaticMesh);
        for (const auto& [id, type] : renderResources)
            RequestUntyped(id, type);
        for (const auto& [id, type] : resources)
            RequestUntyped(id, type);
    }

    void AssetManager::SetExpectedSources(std::set<SourceAssetID> sources)
    {
        std::lock_guard lock(m_Mutex);
        const auto      before = std::exchange(m_Expected, std::move(sources));
        // What was awaited and will not come has failed now: for whoever keeps the state by the change revision too.
        for (const auto& [id, entry] : m_Entries)
            if (before.count(id.GetSourceID()) && !m_Expected.count(id.GetSourceID()) &&
                entry.State == AssetLoadState::Failed && entry.Error && entry.Error->Code == AssetErrorCode::NotFound)
                NotifyChange(id);
    }

    bool AssetManager::IsExpected(AssetID id, const Entry& entry) const
    {
        return entry.State == AssetLoadState::Failed && entry.Error && entry.Error->Code == AssetErrorCode::NotFound &&
               m_Expected.count(id.GetSourceID());
    }

    std::vector<AssetID> AssetChangeObserver::Drain()
    {
        std::lock_guard             lock(m_Mutex);
        std::vector<AssetID>        result;
        if (!m_Changes.empty())
            result.swap(m_Changes);
        return result;
    }
    void AssetChangeObserver::Recycle(std::vector<AssetID> batch)
    {
        batch.clear();
        std::lock_guard lock(m_Mutex);
        // A worker may have notified us while the scene processed this batch.
        if (m_Changes.empty() && m_Changes.capacity() < batch.capacity())
            batch.swap(m_Changes);
    }
    std::shared_ptr<AssetChangeObserver> AssetManager::ObserveChanges(bool includeRuntime)
    {
        auto observer              = std::make_shared<AssetChangeObserver>();
        observer->m_IncludeRuntime = includeRuntime;
        std::lock_guard             lock(m_Mutex);
        m_Observers.push_back(observer);
        return observer;
    }
    void AssetManager::NotifyChange(AssetID id)
    {
        m_ChangeRevision.fetch_add(1, std::memory_order_release);
        for (auto it = m_Observers.begin(); it != m_Observers.end();)
            if (auto observer = it->lock())
            {
                std::lock_guard lock(observer->m_Mutex);
                if (observer->m_IncludeRuntime || !id.IsRuntime())
                    observer->m_Changes.push_back(id);
                ++it;
            }
            else
                it = m_Observers.erase(it);
    }

    AssetManager::AssetManager(Ref<IAssetProvider>       provider,
                               Ref<const AssetRegistry>  registry,
                               AssetManagerSpecification spec) :
        m_Provider(std::move(provider)), m_Target(std::move(spec.Target)), m_Loaders(std::move(spec.Loaders)),
        m_ProductDamaged(std::move(spec.ProductDamaged)), m_Registry(std::move(registry))
    {
        CORE_ASSERT(m_Provider, "AssetManager requires a Product provider");
        if (!m_Registry)
            m_Registry = CreateRef<const AssetRegistry>();
        const uint32_t workers = std::max(1u, spec.WorkerCount);
        for (uint32_t i = 0; i < workers; ++i)
            m_Workers.emplace_back([this] { WorkerLoop(); });
    }

    AssetManager::~AssetManager()
    {
        {
            std::lock_guard lock(m_Mutex);
            m_Stopping = true;
            m_Queue.clear();
        }
        m_Changed.notify_all();
        for (auto& worker : m_Workers)
            worker.join();
    }

    uint64_t AssetManager::BeginLoad(AssetID id, AssetType type)
    {
        auto& entry  = m_Entries[id];
        entry        = {};
        entry.Type   = type;
        entry.Ticket = ++m_NextTicket;
        return entry.Ticket;
    }

    std::variant<Ref<const Asset>, AssetError> AssetManager::ReadAndDecode(AssetID id, AssetType type)
    {
        if (id == RibbonBlendMaterialID() || id == SpriteLitMaterialID() || id == SpriteUnlitMaterialID())
        {
            if (type != AssetType::Material)
                return AssetError {AssetErrorCode::InvalidArgument, "Sprite materials require a Material field"};
            return Ref<const Asset>(GetSpriteMaterialAsset(id));
        }
        if (id == SixWaySmokeMaterialID())
        {
            if (type != AssetType::Material)
                return AssetError {AssetErrorCode::InvalidArgument, "SixWaySmoke is a Material asset"};
            return Ref<const Asset>(GetSixWaySmokeMaterialAsset());
        }
        if (id == StandardShaderID() || id == SixWaySmokeShaderID())
        {
            if (type != AssetType::Shader)
                return AssetError {AssetErrorCode::InvalidArgument,
                                   id == StandardShaderID() ? "Standard is a Shader asset" :
                                                              "Kans3D/SixWaySmoke is a Shader asset"};
            try
            {
                return Ref<const Asset>(id == StandardShaderID() ? GetStandardShaderAsset() :
                                                                   GetSixWaySmokeShaderAsset());
            }
            catch (const std::exception& error)
            {
                return AssetError {AssetErrorCode::InvalidData, error.what()};
            }
        }
        Ref<const AssetRegistry> registry = GetRegistry();
        const auto               record   = registry->Find(id, m_Target);
        if (!record && type == AssetType::StaticMesh)
        {
            // The editor requests old part IDs after loading their ModelAsset.
            // These are views, never additional published geometry Products.
            std::optional<ModelSectionIdentity> part;
            Ref<const MeshAsset>                source;
            {
                std::lock_guard lock(m_Mutex);
                for (const auto& [modelID, entry] : m_Entries)
                    if (entry.Type == AssetType::Model && entry.Value)
                    {
                        const auto model = std::static_pointer_cast<const ModelAsset>(entry.Value);
                        for (const auto& identity : model->GetMeshData().SectionIdentities)
                            if (identity.OldMesh == id)
                            {
                                part = identity;
                                break;
                            }
                        if (part)
                            break;
                    }
                if (part)
                {
                    const auto loaded = m_Entries.find(part->Mesh);
                    if (loaded != m_Entries.end() && loaded->second.Type == AssetType::StaticMesh &&
                        loaded->second.Value)
                        source = std::static_pointer_cast<const MeshAsset>(loaded->second.Value);
                }
            }
            if (part && part->Mesh != id)
            {
                if (!source)
                {
                    auto loaded = ReadAndDecode(part->Mesh, type);
                    if (auto* error = std::get_if<AssetError>(&loaded))
                        return *error;
                    source = std::static_pointer_cast<const MeshAsset>(std::get<Ref<const Asset>>(loaded));
                    // Share the decoded group with subsequent compatibility requests.
                    // Do not replace an independently loading canonical asset.
                    {
                        std::lock_guard lock(m_Mutex);
                        if (m_Registry == registry && !m_Entries.count(part->Mesh))
                        {
                            BeginLoad(part->Mesh, type);
                            auto& entry = m_Entries.at(part->Mesh);
                            entry.State = AssetLoadState::Ready;
                            entry.Value = source;
                            NotifyChange(part->Mesh);
                        }
                    }
                    m_Changed.notify_all();
                }
                const auto& shared = source->GetGeometry();
                if (part->Section >= shared.Sections.size())
                    return AssetError {AssetErrorCode::InvalidData, "Model part refers to a missing mesh section"};
                const auto& section = shared.Sections[part->Section];
                const auto& slot    = source->GetMaterialSlots()[section.MaterialSlot];
                MeshData    view;
                view.VertexFormat      = shared.VertexFormat;
                view.Skeleton          = shared.Skeleton;
                view.JointBounds       = shared.JointBounds;
                view.SkinBindTransform = shared.SkinBindTransform;
                view.Material          = slot.DefaultMaterial;
                view.AuthoredMaterial  = slot.AuthoredMaterial;
                view.MaterialSlots     = {slot};
                view.LocalBounds       = section.LocalBounds;
                view.Sections          = {{0, section.IndexCount, 0, section.LocalBounds}};
                std::unordered_map<uint32_t, uint32_t> vertices;
                for (uint32_t i = section.FirstIndex; i < section.FirstIndex + section.IndexCount; ++i)
                {
                    const auto index  = shared.Indices[i];
                    const auto mapped = vertices.emplace(index, static_cast<uint32_t>(view.Vertices.size()));
                    if (mapped.second)
                    {
                        view.Vertices.push_back(shared.Vertices[index]);
                        if (!shared.Skin.empty())
                            view.Skin.push_back(shared.Skin[index]);
                    }
                    view.Indices.push_back(mapped.first->second);
                }
                auto asset     = CreateRef<MeshAsset>(std::move(view));
                asset->assetID = id;
                return Ref<const Asset>(std::move(asset));
            }
        }
        if (!record)
            return AssetError {AssetErrorCode::NotFound, "Asset " + id.ToString() + " is not in the Registry"};
        if (record->Metadata.Type != type)
            return AssetError {AssetErrorCode::InvalidArgument,
                               "Asset " + id.ToString() + " has a different type than requested"};
        const auto* decoder = m_Loaders.Find(type);
        if (!decoder)
            return AssetError {AssetErrorCode::NotImplemented, "No runtime loader for asset type"};
        try
        {
            if (type == AssetType::Texture && m_Provider->SupportsRanges())
            {
                const auto setting = std::getenv("KANS_STREAMING");
                if (!setting || std::string_view(setting) != "0")
                    if (auto texture = ReadTextureTail(m_Provider, *record))
                        return Ref<const Asset>(std::move(texture));
            }
            auto bytes = [&] {
                KANS_PROFILE_SCOPE("Read and verify asset product");
                return m_Provider->Read(*record);
            }();
            if (auto* error = std::get_if<AssetError>(&bytes))
            {
                if (m_ProductDamaged && error->Code == AssetErrorCode::DamagedProduct)
                {
                    bool report;
                    {
                        std::lock_guard lock(m_Mutex);
                        report = m_ReportedFiles.insert(record->Location.RelativeFile.ToString()).second;
                    }
                    if (report)
                        m_ProductDamaged(*record, *error);
                }
                return std::move(*error);
            }
            const auto&      data = std::get<std::vector<std::byte>>(bytes);
            if (record->IsMeshAlias())
            {
                auto decoded = DecodeMeshProductAlias(data.data(), data.size());
                if (const auto* error = std::get_if<AssetError>(&decoded))
                    return *error;
                auto&       alias        = std::get<MeshProductAlias>(decoded);
                const auto  target       = registry->Find(alias.Geometry, m_Target);
                const auto& dependencies = record->Metadata.Dependencies;
                // Aliases point directly to concrete geometry in the same import generation.
                if (alias.Geometry.GetSourceID() != id.GetSourceID() || !target || target->IsMeshAlias() ||
                    target->Metadata.Type != AssetType::StaticMesh || dependencies.empty() ||
                    dependencies.front() != alias.Geometry)
                    return AssetError {AssetErrorCode::InvalidData, "Invalid mesh alias target"};
                auto loaded = LoadBlocking(alias.Geometry, type, &*target);
                if (const auto* error = std::get_if<AssetError>(&loaded))
                    return *error;
                auto geometry = std::static_pointer_cast<const MeshAsset>(std::get<Ref<const Asset>>(loaded));
                if (geometry->GetMaterialSlots().size() != alias.MaterialSlots.size() ||
                    !geometry->GetGeometry().Skin.empty())
                    return AssetError {AssetErrorCode::InvalidData, "Incompatible mesh alias target"};
                auto asset     = CreateRef<MeshAsset>(std::move(geometry), std::move(alias.MaterialSlots));
                asset->assetID = id;
                return Ref<const Asset>(std::move(asset));
            }
            AssetLoadContext context {id, type, data.data(), data.size()};
            auto             decoded = [&] {
                KANS_PROFILE_SCOPE("Decode asset product");
                return (*decoder)(context);
            }();
            if (const auto* error = std::get_if<AssetError>(&decoded);
                error && error->Code == AssetErrorCode::StaleShaderContract)
            {
                auto rebuilt = m_Provider->RebuildStale(*record);
                if (auto* fresh = std::get_if<std::vector<std::byte>>(&rebuilt))
                {
                    AssetLoadContext retry {id, type, fresh->data(), fresh->size()};
                    decoded = (*decoder)(retry); // One repair attempt; never recurse on a bad fresh build.
                    if (auto* failure = std::get_if<AssetError>(&decoded))
                        decoded = AssetError {AssetErrorCode::StaleShaderContract, failure->Message};
                }
                else if (const auto& failure = std::get<AssetError>(rebuilt);
                         failure.Code != AssetErrorCode::NotImplemented)
                    decoded = AssetError {AssetErrorCode::StaleShaderContract, failure.Message};
            }
            if (auto* error = std::get_if<AssetError>(&decoded))
                return std::move(*error);
            auto asset = std::get<Ref<Asset>>(std::move(decoded));
            if (!asset || asset->assetID != id || asset->GetAssetType() != type)
                return AssetError {AssetErrorCode::InvalidData, "Loader returned an asset with the wrong identity"};
            if (type == AssetType::Material)
            {
                const auto material = std::static_pointer_cast<const MaterialDataAsset>(asset);
                const auto shaderID = material->GetData().Shader;
                if (shaderID.IsValid() && !IsStandardShader(shaderID) && shaderID != SixWaySmokeShaderID())
                {
                    uint64_t shaderTicket = 0;
                    {
                        std::lock_guard lock(m_Mutex);
                        // Own a new dependency load inline: waiting for a queued shader here
                        // could deadlock a pool occupied by materials. An existing load proceeds.
                        if (m_Registry == registry && m_Entries.find(shaderID) == m_Entries.end())
                            shaderTicket = BeginLoad(shaderID, AssetType::Shader);
                    }
                    if (shaderTicket)
                        RunLoad(shaderID, shaderTicket);
                    // Keep material parameters/render state even if the fresh shader fails.
                    // Its shared failed entry supplies the renderer's one-time fallback error.
                }
            }
            return Ref<const Asset>(std::move(asset));
        }
        catch (const std::exception& error)
        {
            return AssetError {AssetErrorCode::IoError, std::string("Asset load failed: ") + error.what()};
        }
    }

    void AssetManager::RunLoad(AssetID id, uint64_t ticket)
    {
        AssetType type;
        {
            std::lock_guard             lock(m_Mutex);
            const auto                  found = m_Entries.find(id);
            if (found == m_Entries.end() || found->second.Ticket != ticket || found->second.Running ||
                found->second.State != AssetLoadState::Loading)
                return;
            found->second.Running = true;
            type = found->second.Type;
        }
        auto             result = ReadAndDecode(id, type);
        Ref<const Asset> discarded;
        {
            std::lock_guard             lock(m_Mutex);
            const auto                  found = m_Entries.find(id);
            // The entry was evicted or restarted while loading; drop this result.
            if (found == m_Entries.end() || found->second.Ticket != ticket)
            {
                if (auto* value = std::get_if<Ref<const Asset>>(&result))
                    discarded = std::move(*value);
            }
            else if (auto* error = std::get_if<AssetError>(&result))
            {
                found->second.State = AssetLoadState::Failed;
                found->second.Error = std::move(*error);
                if (found->second.Type == AssetType::Model || found->second.Type == AssetType::StaticMesh)
                    NotifyChange(id);
            }
            else
            {
                found->second.State = AssetLoadState::Ready;
                found->second.Value = std::get<Ref<const Asset>>(std::move(result));
                NotifyChange(id);
            }
        }
        m_Changed.notify_all();
    }

    std::variant<Ref<const Asset>, AssetError>
    AssetManager::LoadBlocking(AssetID id, AssetType type, const ProductRecord* expectedGeometry)
    {
        if (!id.IsValid())
            return AssetError {AssetErrorCode::InvalidArgument, "Invalid asset ID"};
        if (id.IsRuntime())
        {
            auto status = RequestEntry(id, type);
            if (status.Asset)
                return status.Asset;
            return status.Error.value_or(AssetError {AssetErrorCode::NotFound, "Runtime asset unavailable"});
        }
        uint64_t                     attempted = 0;
        std::unique_lock             lock(m_Mutex);
        while (true)
        {
            if (expectedGeometry)
            {
                const auto current = m_Registry->Find(id, m_Target);
                if (!current || current->IsMeshAlias() || !SameProductContent(*expectedGeometry, *current))
                    return AssetError {AssetErrorCode::InvalidData, "Mesh alias target changed during load"};
            }
            auto found = m_Entries.find(id);
            if (found != m_Entries.end())
            {
                auto& entry = found->second;
                // A failed entry of another type was a bad request; reload with this type.
                if (entry.Type != type && entry.State != AssetLoadState::Failed)
                    return AssetError {AssetErrorCode::InvalidArgument,
                                       "Asset " + id.ToString() + " has a different type than requested"};
                if (entry.State == AssetLoadState::Ready)
                    return entry.Value;
                if (entry.State == AssetLoadState::Loading)
                {
                    // An alias loader can claim a queued canonical job. Waiting for a
                    // queued dependency could deadlock if all workers are loading aliases.
                    if (expectedGeometry && !entry.Running)
                    {
                        attempted = entry.Ticket;
                        lock.unlock();
                        RunLoad(id, attempted);
                        lock.lock();
                    }
                    else
                        m_Changed.wait(lock);
                    continue;
                }
                if (entry.Type == type && (entry.Ticket == attempted || expectedGeometry ||
                                           (entry.Error && (entry.Error->Code == AssetErrorCode::StaleShaderContract ||
                                                            HandlesDamage(entry.Error)))))
                    return *entry.Error;
            }
            attempted = BeginLoad(id, type);
            if (type == AssetType::Texture && m_Provider->SupportsRanges() &&
                std::none_of(m_Workers.begin(), m_Workers.end(), [](const std::thread& worker) {
                    return worker.get_id() == std::this_thread::get_id();
                }))
            {
                // A blocking CPU caller may need the result immediately. Keep the IO on a loader.
                m_Queue.emplace_back(id, attempted);
                m_Changed.notify_all();
                continue;
            }
            lock.unlock();
            RunLoad(id, attempted);
            lock.lock();
        }
    }

    AssetLoadStatus<Asset> AssetManager::RequestUntyped(AssetID id, AssetType type)
    {
        // These immutable engine assets need neither disk I/O nor a worker.
        // A cold view must select the same pass as every following frame.
        if (type == AssetType::Material)
            if (auto sprite = GetSpriteMaterialAsset(id))
            {
                AssetLoadStatus<Asset> ready;
                ready.State = AssetLoadState::Ready;
                ready.Asset = std::move(sprite);
                return ready;
            }
        auto status = RequestEntry(id, type);
        if (id.IsValid() && !status.IsReady())
            RecordLoadIssue(id, type, status.Error);
        return status;
    }

    static AssetLoadStatus<Asset> ReleasedAsset(AssetID id, const std::unordered_map<AssetID, std::string>& names)
    {
        auto it    = names.find(id);
        auto label = it == names.end() ? id.ToString() : it->second;
        return {AssetLoadState::Failed, {}, AssetError {AssetErrorCode::NotFound, "Released runtime asset " + label}};
    }

    AssetLoadStatus<Asset> AssetManager::RequestEntry(AssetID id, AssetType type)
    {
        AssetLoadStatus<Asset> status;
        if (!id.IsValid())
        {
            status.State = AssetLoadState::Failed;
            status.Error = AssetError {AssetErrorCode::InvalidArgument, "Invalid asset ID"};
            return status;
        }
        {
            std::lock_guard             lock(m_Mutex);
            const auto                  found = m_Entries.find(id);
            if (found == m_Entries.end() ||
                (found->second.Type != type && found->second.State == AssetLoadState::Failed))
            {
                if (id.IsRuntime())
                    return ReleasedAsset(id, m_Released);
                if (type == AssetType::Prefab && !m_Expected.count(id.GetSourceID()) && !m_Registry->Find(id, m_Target))
                {
                    status.State = AssetLoadState::Failed;
                    status.Error = AssetError {AssetErrorCode::NotFound, "Missing prefab " + id.ToString()};
                    return status;
                }
                m_Queue.emplace_back(id, BeginLoad(id, type));
            }
            else if (found->second.Type != type)
            {
                status.State = AssetLoadState::Failed;
                status.Error = AssetError {AssetErrorCode::InvalidArgument,
                                           "Asset " + id.ToString() + " has a different type than requested"};
                return status;
            }
            else if (IsExpected(id, found->second))
                return status; // Loading.
            else
            {
                status.State = found->second.State;
                status.Asset = found->second.Value;
                status.Error = found->second.Error;
                return status;
            }
        }
        m_Changed.notify_all();
        return status;
    }

    Ref<const Asset> AssetManager::GetLoadedUntyped(AssetID id, AssetType type) const
    {
        std::lock_guard             lock(m_Mutex);
        const auto                  found = m_Entries.find(id);
        if (found == m_Entries.end() || found->second.Type != type)
            return nullptr;
        return found->second.Value;
    }

    void AssetManager::WorkerLoop()
    {
        KANS_PROFILE_THREAD("Asset loader");
        std::unique_lock lock(m_Mutex);
        while (true)
        {
            m_Changed.wait(lock, [this] { return m_Stopping || !m_Queue.empty(); });
            if (m_Stopping)
                return;
            const auto [id, ticket] = m_Queue.front();
            m_Queue.pop_front();
            lock.unlock();
            {
                KANS_PROFILE_SCOPE("Asset loader job");
                RunLoad(id, ticket);
            }
            lock.lock();
        }
    }

    std::variant<ProductChangeSet, AssetError> AssetManager::SetRegistry(Ref<const AssetRegistry> registry)
    {
        KANS_PROFILE_SCOPE("Swap asset registry");
        if (!registry)
            return AssetError {AssetErrorCode::InvalidArgument, "Cannot set a null Registry"};
        std::vector<Ref<const Asset>> retired;
        ProductChangeSet              changes;
        {
            std::lock_guard             lock(m_Mutex);
            auto                        compared = CompareAssetRegistries(*m_Registry, *registry, m_Target);
            if (auto* error = std::get_if<AssetError>(&compared))
                return std::move(*error);
            changes    = std::get<ProductChangeSet>(std::move(compared));
            if (!changes.Modified.empty() || !changes.Removed.empty())
            {
                std::unordered_set<AssetID> changed(changes.Modified.begin(), changes.Modified.end());
                changed.insert(changes.Removed.begin(), changes.Removed.end());
                const std::unordered_set<AssetID> added(changes.Added.begin(), changes.Added.end());
                for (const auto& record : registry->GetAllProducts())
                    if (record.Target == m_Target && record.IsMeshAlias() && !record.Metadata.Dependencies.empty() &&
                        changed.count(record.Metadata.Dependencies.front()) &&
                        !changed.count(record.Metadata.assetID) && !added.count(record.Metadata.assetID))
                        changes.Modified.push_back(record.Metadata.assetID);
                std::sort(changes.Modified.begin(), changes.Modified.end());
            }
            auto evict = [&](AssetID id) {
                NotifyChange(id);
                const auto found = m_Entries.find(id);
                if (found == m_Entries.end())
                    return;
                retired.push_back(std::move(found->second.Value));
                m_Entries.erase(found);
            };
            // A worker may still be publishing a miss from the previous registry.
            for (AssetID id : changes.Added)
                evict(id);
            for (AssetID id : changes.Modified)
                evict(id);
            for (AssetID id : changes.Removed)
                evict(id);
            // Failures may have been caused by the previous Registry; allow a retry.
            for (auto it = m_Entries.begin(); it != m_Entries.end();)
            {
                // A repair can publish identical content before the worker has returned
                // the failure for the old file. Retire that ticket too.
                bool replaced = false;
                if (m_ProductDamaged && it->second.State == AssetLoadState::Loading)
                {
                    const auto prior = m_Registry->Find(it->first, m_Target);
                    const auto fresh = registry->Find(it->first, m_Target);
                    replaced         = prior && fresh && prior->Location.RelativeFile != fresh->Location.RelativeFile;
                }
                // Part views have no Registry entry. Their bindings may change on reimport.
                if (replaced || it->second.State == AssetLoadState::Failed ||
                    (!it->second.RuntimeAsset && !IsBuiltinAsset(it->first) && !registry->Find(it->first, m_Target)))
                {
                    NotifyChange(it->first);
                    retired.push_back(std::move(it->second.Value));
                    it = m_Entries.erase(it);
                }
                else
                    ++it;
            }
            if (m_Registry != registry)
            {
                m_Models.clear();
                m_IndexedModels = false;
            }
            m_Registry = std::move(registry);
        }
        m_Changed.notify_all();
        return changes;
    }

    void AssetManager::IndexPaths(ScriptPaths paths)
    {
        std::lock_guard lock(m_Mutex);
        m_Paths.clear();
        m_SourceHandles.clear();
        auto add = [&](AssetType type, const std::string& path, AssetID id) {
            auto [item, inserted] = m_Paths.emplace(std::make_pair(type, path), id);
            if (!inserted)
                item->second = {};
        };
        m_Registry->ForEachProduct(m_Target, [&](const auto& product) {
            auto id = product.Metadata.assetID;
            m_SourceHandles.emplace(id.GetSourceID().GetUUID(), id.GetSourceID());
            auto found = paths.find(id);
            if (found == paths.end())
                return;
            add(product.Metadata.Type, found->second, id);
            paths.erase(found);
        });
        // Only scene files have script paths without a product.
        for (const auto& [id, path] : paths)
        {
            m_SourceHandles.emplace(id.GetSourceID().GetUUID(), id.GetSourceID());
            add(AssetType::Scene, path, id);
        }
    }

    AssetID AssetManager::FromHandle(uint64_t source, uint64_t local) const
    {
        if (source == AssetID::RuntimeSource().GetUUID() && local)
            return {AssetID::RuntimeSource(), local};
        if (!source || !local)
            return {};
        std::lock_guard lock(m_Mutex);
        auto            found = m_SourceHandles.find(source);
        if (found != m_SourceHandles.end())
            return {found->second, local};
        return {SourceAssetID::FromString(fmt::format("{:016x}", source)), local};
    }

    std::vector<AssetID> AssetManager::FindPaths(AssetType type, const std::string& path, bool prefix) const
    {
        std::lock_guard                                lock(m_Mutex);
        std::vector<decltype(m_Paths)::const_iterator> matches;
        for (auto it = m_Paths.lower_bound({type, path}); it != m_Paths.end() && it->first.first == type; ++it)
        {
            auto& name = it->first.second;
            if (prefix ? name.compare(0, path.size(), path) != 0 : name != path)
                break;
            if (it->second.IsValid())
                matches.push_back(it);
        }
        std::stable_sort(matches.begin(), matches.end(), [](auto a, auto b) {
            return NaturalLess(a->first.second, b->first.second);
        });
        std::vector<AssetID> result;
        for (auto it : matches)
            result.push_back(it->second);
        return result;
    }

    AssetLoadStatus<Asset> AssetManager::Preload(AssetID id)
    {
        if (id.IsRuntime())
        {
            Ref<const Asset> source;
            {
                std::lock_guard lock(m_Mutex);
                auto            found = m_Entries.find(id);
                if (found == m_Entries.end())
                    return ReleasedAsset(id, m_Released);
                source = found->second.Value;
            }
            if (source->GetAssetType() == AssetType::Sprite)
            {
                const auto& sprite = static_cast<const SpriteAsset&>(*source);
                for (auto map : sprite.Maps)
                    if (map.IsValid())
                        if (auto status = Preload(map); !status.IsReady())
                            return status;
                return Preload(sprite.Texture);
            }
            if (source->GetAssetType() == AssetType::SpriteAnimation)
                for (const auto& movement : static_cast<const SpriteAnimation&>(*source).Animations)
                    for (const auto& frame : movement.Frames)
                        if (auto result = Preload(frame.Sprite); !result.IsReady())
                            return result;
            if (source->GetAssetType() == AssetType::Material)
                for (const auto& map : static_cast<const MaterialDataAsset&>(*source).GetData().Textures)
                    if (map.Texture.IsValid())
                        if (auto result = Preload(map.Texture); !result.IsReady())
                            return result;
            return {AssetLoadState::Ready, source, {}};
        }
        auto                        registry = GetRegistry();
        auto                        root     = registry->Find(id, m_Target);
        bool                        sprites  = root && root->Metadata.Type == AssetType::SpriteAnimation;
        std::vector<AssetID>        pending {id};
        std::unordered_set<AssetID> seen;
        AssetLoadStatus<Asset>      result;
        result.State = AssetLoadState::Ready;
        while (!pending.empty())
        {
            auto current = pending.back();
            pending.pop_back();
            if (!seen.insert(current).second || IsBuiltinAsset(current))
                continue;
            auto record = registry->Find(current, m_Target);
            if (!record)
                return {AssetLoadState::Failed,
                        {},
                        AssetError {AssetErrorCode::NotFound, "Missing product " + current.ToString()}};
            auto status = RequestUntyped(current, record->Metadata.Type);
            if (status.State == AssetLoadState::Failed)
                return status;
            if (!status.IsReady() ||
                (sprites && record->Metadata.Type == AssetType::Texture && !SpriteTextureReady(current)))
                result.State = AssetLoadState::Loading;
            auto& deps = record->Metadata.Dependencies;
            pending.insert(pending.end(), deps.begin(), deps.end());
        }
        return result;
    }

    void AssetManager::IndexModels(const std::unordered_map<SourceAssetID, AssetPath>& sources)
    {
        std::lock_guard lock(m_Mutex);
        m_IndexedModels = true;
        m_Models.clear();
        if (sources.empty())
            return;
        m_Registry->ForEachProduct(m_Target, [&](const auto& product) {
            if (product.Metadata.Type == AssetType::Model || product.Metadata.Type == AssetType::Prefab)
            {
                const auto source = sources.find(product.Metadata.assetID.GetSourceID());
                if (source != sources.end())
                {
                    auto [item, inserted] = m_Models.emplace(source->second, product.Metadata.assetID);
                    if (!inserted && item->second != product.Metadata.assetID)
                        item->second = {};
                }
            }
        });
    }

    AssetID AssetManager::ResolveModelPath(const std::string& name)
    {
        const AssetPath  path(std::filesystem::u8path(name));
        std::unique_lock lock(m_Mutex);
        const auto       found = m_Models.find(path);
        if (found != m_Models.end())
            return found->second;
        const auto registry = m_Registry;
        const auto indexed  = m_IndexedModels;
        lock.unlock();
        // Standalone managers can have a registry without a project source index.
        AssetID     asset;
        std::string reason;
        const auto& root = KansFileSystem::GetAssetFolder();
        if (!indexed && path.IsValid() && !root.empty())
        {
            auto sidecar = root / path.GetPath();
            sidecar += ".kmeta";
            auto metadata = SourceAssetMetaSerializer::Load(sidecar, path);
            if (const auto* error = std::get_if<AssetError>(&metadata))
                reason = ": " + error->Message;
            else if (const auto* source = std::get_if<SourceAssetMetadata>(&metadata))
                for (const auto& product : registry->GetAllProducts())
                    if (product.Target == m_Target &&
                        (product.Metadata.Type == AssetType::Model || product.Metadata.Type == AssetType::Prefab) &&
                        product.Metadata.assetID.GetSourceID() == source->sourceAssetID)
                    {
                        if (asset.IsValid())
                        {
                            asset = {};
                            reason = ": ambiguous path";
                            break;
                        }
                        asset = product.Metadata.assetID;
                    }
        }
        lock.lock();
        if (registry != m_Registry)
            return {};
        const auto inserted = m_Models.emplace(path, asset).second;
        lock.unlock();
        if (inserted && !asset.IsValid() && Log::GetCoreLogger())
            CORE_WARN("Cannot instantiate {}: unknown model path or prefab{}", name, reason);
        return asset;
    }

    Ref<const AssetRegistry> AssetManager::GetRegistry() const
    {
        std::lock_guard lock(m_Mutex);
        return m_Registry;
    }

    void AssetManager::PublishRuntime(Ref<const Asset> asset)
    {
        const auto      id   = asset->assetID;
        const auto      type = asset->GetAssetType();
        std::lock_guard lock(m_Mutex);
        if (!id.IsValid() || !id.IsRuntime() || m_Registry->Find(id, m_Target))
            throw std::invalid_argument("Expected a runtime asset");
        m_Entries[id] = {AssetLoadState::Ready, type, std::move(asset), {}, ++m_NextTicket, false, true};
        NotifyChange(id);
    }

    void AssetManager::PublishRuntimeMaterial(Ref<const MaterialDataAsset> material)
    {
        const auto      id = material->assetID;
        std::lock_guard lock(m_Mutex);
        if (!id.IsValid() || m_Registry->Find(id, m_Target))
            throw std::invalid_argument("Invalid runtime material");
        m_Entries[id] = {
            AssetLoadState::Ready, AssetType::Material, std::move(material), {}, ++m_NextTicket, false, true};
        NotifyChange(id);
    }

    void AssetManager::PublishRuntimeTexture(Ref<const TextureAsset> texture)
    {
        const auto      id = texture->assetID;
        std::lock_guard lock(m_Mutex);
        if (!id.IsValid() || !texture->Resident().RenderTexture || m_Registry->Find(id, m_Target))
            throw std::invalid_argument("Invalid runtime texture");
        auto& entry = m_Entries[id];
        entry       = {AssetLoadState::Ready, AssetType::Texture, std::move(texture), {}, ++m_NextTicket, false, true};
        NotifyChange(id);
    }

    void AssetManager::ReleaseRuntime(AssetID id, const std::string& name)
    {
        if (!id.IsRuntime())
            return;
        {
            std::lock_guard lock(m_Mutex);
            m_Released.emplace(id, name);
        }
        Unload(id);
    }

    bool AssetManager::IsRuntimeReleased(AssetID id) const
    {
        std::lock_guard lock(m_Mutex);
        return m_Released.count(id) != 0;
    }

    void AssetManager::Unload(AssetID id)
    {
        Ref<const Asset> retired;
        {
            std::lock_guard             lock(m_Mutex);
            const auto                  found = m_Entries.find(id);
            if (found == m_Entries.end())
                return;
            NotifyChange(id);
            retired = std::move(found->second.Value);
            m_Entries.erase(found);
        }
        m_Changed.notify_all();
    }

    size_t AssetManager::CollectUnused()
    {
        std::vector<Ref<const Asset>> retired;
        std::lock_guard               lock(m_Mutex);
        for (auto it = m_Entries.begin(); it != m_Entries.end();)
        {
            if (it->second.State == AssetLoadState::Ready && it->second.Value.use_count() == 1)
            {
                retired.push_back(std::move(it->second.Value));
                it = m_Entries.erase(it);
            }
            else
                ++it;
        }
        return retired.size();
    }

    size_t AssetManager::GetResidentCount() const
    {
        std::lock_guard             lock(m_Mutex);
        size_t                      count = 0;
        for (const auto& [id, entry] : m_Entries)
            count += entry.State == AssetLoadState::Ready;
        return count;
    }
} // namespace Kans
