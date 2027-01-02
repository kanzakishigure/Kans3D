#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/Core/Debug/Profiler.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include "Kans3D/Asset/AssetRegistry.h"
#include "Kans3D/Asset/Loader/AssetLoaderRegistry.h"
#include "Kans3D/Asset/Storage/AssetProvider.h"

namespace Kans
{
    enum class AssetLoadState
    {
        Loading,
        Ready,
        Failed
    };

    template<typename T>
    struct AssetLoadStatus
    {
        AssetLoadState            State = AssetLoadState::Loading;
        Ref<const T>              Asset;
        std::optional<AssetError> Error;

        bool IsReady() const { return State == AssetLoadState::Ready; }
    };

    // A missing error means the request was still loading when observed.
    struct AssetLoadRequests
    {
        std::map<std::pair<AssetID, AssetType>, std::optional<AssetError>> Items;
    };

    class AssetManager;

    // Thread-local attribution to the innermost scope. Scene and render scopes
    // are owned by their calling thread. Load workers never access their state.
    class AssetRequestScope
    {
    public:
        AssetRequestScope(const AssetManager* manager, AssetLoadRequests& requests);
        ~AssetRequestScope();
        AssetRequestScope(const AssetRequestScope&)            = delete;
        AssetRequestScope& operator=(const AssetRequestScope&) = delete;

    private:
        const AssetManager*                    m_Manager;
        AssetLoadRequests&                     m_Requests;
        AssetRequestScope*                     m_Previous;
        static thread_local AssetRequestScope* s_Current;
        friend class AssetManager;
    };

    struct AssetManagerSpecification
    {
        std::string         Target      = "default";
        uint32_t            WorkerCount = 2;
        AssetLoaderRegistry Loaders     = AssetLoaderRegistry::CreateDefault();
        // Handle damage once per file on the loader thread. A handled failure still reaches
        // the typed caller, but does not block loading the rest of the scene.
        std::function<void(const ProductRecord&, const AssetError&)> ProductDamaged;
    };

    // Each observer drains its own queue on the scene thread. Workers only enqueue IDs.
    class AssetChangeObserver
    {
    public:
        std::vector<AssetID> Drain();
        void                 Recycle(std::vector<AssetID> batch);

    private:
        std::mutex           m_Mutex;
        std::vector<AssetID> m_Changes;
        bool                 m_IncludeRuntime = true;
        friend class AssetManager;
    };

    // Runtime CPU asset cache. Resolves AssetIDs through a Registry snapshot, reads
    // Product bytes from a provider and decodes them. A source-aware provider may
    // repair stale products through its normal import path.
    //
    // Loaded assets are immutable and shared: a returned Ref stays valid after the
    // asset is unloaded or replaced. Each AssetID is loaded at most once at a time.
    class AssetManager
    {
    public:
        KANS_API AssetManager(Ref<IAssetProvider>       provider,
                              Ref<const AssetRegistry>  registry,
                              AssetManagerSpecification spec = {});
        KANS_API ~AssetManager();
        AssetManager(const AssetManager&)            = delete;
        AssetManager& operator=(const AssetManager&) = delete;

        // Blocking load retries transient failures. Engine-contract failures remain
        // cached until Registry invalidation or Unload.
        template<typename T>
        std::variant<Ref<const T>, AssetError> Load(AssetID id)
        {
            auto result = LoadBlocking(id, T::GetStaticType());
            if (auto* error = std::get_if<AssetError>(&result))
            {
                RecordLoadIssue(id, T::GetStaticType(), *error);
                return std::move(*error);
            }
            return std::static_pointer_cast<const T>(std::get<Ref<const Asset>>(std::move(result)));
        }

        // Non-blocking load for per-frame polling. Queues the asset on first use;
        // a failure is reported until the Registry changes or the asset is unloaded.
        template<typename T>
        AssetLoadStatus<T> Request(AssetID id)
        {
            auto               status = RequestUntyped(id, T::GetStaticType());
            AssetLoadStatus<T> result;
            result.State = status.State;
            result.Asset = std::static_pointer_cast<const T>(status.Asset);
            result.Error = std::move(status.Error);
            return result;
        }

        // Queue a Product and its registered dependencies using their declared types.
        KANS_API void RequestProducts(const std::vector<AssetID>& ids);
        KANS_API void RefreshLoadRequests(AssetLoadRequests& requests) const;
        KANS_API void RecordLoadIssue(AssetID id, AssetType type, const std::optional<AssetError>& error) const;

        // Returns the loaded asset without starting a load.
        template<typename T>
        Ref<const T> GetLoaded(AssetID id) const
        {
            return std::static_pointer_cast<const T>(GetLoadedUntyped(id, T::GetStaticType()));
        }

        bool HandlesDamage(const std::optional<AssetError>& error) const
        {
            return m_ProductDamaged && error && error->Code == AssetErrorCode::DamagedProduct;
        }
        using ScriptPaths = std::map<AssetID, std::string>;
        KANS_API void IndexPaths(ScriptPaths paths);
        KANS_API std::vector<AssetID> FindPaths(AssetType type, const std::string& path, bool prefix) const;
        KANS_API AssetLoadStatus<Asset> Preload(AssetID id);
        // Optional main-thread texture demand from the active rendering device.
        using TextureDemand = std::function<bool(AssetID)>;
        std::weak_ptr<TextureDemand> SpriteTextures;
        bool                         SpriteTextureReady(AssetID id) const
        {
            auto demand = SpriteTextures.lock();
            return !demand || (*demand)(id);
        }
        KANS_API AssetID FromHandle(uint64_t source, uint64_t local) const;
        KANS_API void    IndexModels(const std::unordered_map<SourceAssetID, AssetPath>& sources);
        KANS_API AssetID ResolveModelPath(const std::string& name);

        // Replace the Registry. Cached assets whose Product content changed or was
        // removed are evicted, so the next request loads the new version.
        [[nodiscard]] KANS_API std::variant<ProductChangeSet, AssetError>
                               SetRegistry(Ref<const AssetRegistry> registry);
        KANS_API Ref<const AssetRegistry>                        GetRegistry() const;
        const std::string&                                       GetTarget() const { return m_Target; }

        // Sources whose import is still to come: a Product of theirs that the Registry lacks is loading, not failed. The
        // next Registry, or a list without the source, decides.
        KANS_API void SetExpectedSources(std::set<SourceAssetID> sources);

        KANS_API std::shared_ptr<AssetChangeObserver> ObserveChanges(bool includeRuntime = true);
        uint64_t GetChangeRevision() const { return m_ChangeRevision.load(std::memory_order_acquire); }
        KANS_API void            PublishRuntime(Ref<const Asset> asset);
        KANS_API void            PublishRuntimeMaterial(Ref<const class MaterialDataAsset> material);
        KANS_API void            PublishRuntimeTexture(Ref<const class TextureAsset> texture);
        std::weak_ptr<const int> Lifetime() const { return m_Lifetime; }
        KANS_API void            Unload(AssetID id);
        KANS_API void            ReleaseRuntime(AssetID id, const std::string& name);
        KANS_API bool            IsRuntimeReleased(AssetID id) const;
        KANS_API size_t          CollectUnused();
        KANS_API size_t          GetResidentCount() const;

    private:
        friend class AudioEngine;
        // Audio voices may outlive the manager that supplied their immutable asset.
        const std::shared_ptr<const int>                m_Lifetime = std::make_shared<const int>(0);
        void                                            NotifyChange(AssetID id); // m_Mutex held
        std::atomic<uint64_t>                           m_ChangeRevision {0};
        std::vector<std::weak_ptr<AssetChangeObserver>> m_Observers;
        struct Entry
        {
            AssetLoadState            State = AssetLoadState::Loading;
            AssetType                 Type  = AssetType::None;
            Ref<const Asset>          Value;
            std::optional<AssetError> Error;
            uint64_t                  Ticket = 0;
            bool                      Running = false;
            bool                      RuntimeAsset = false;
        };

        KANS_API std::variant<Ref<const Asset>, AssetError>
                 LoadBlocking(AssetID id, AssetType type, const ProductRecord* expectedGeometry = nullptr);
        KANS_API AssetLoadStatus<Asset>            RequestUntyped(AssetID id, AssetType type);
        AssetLoadStatus<Asset>                     RequestEntry(AssetID id, AssetType type);
        KANS_API Ref<const Asset> GetLoadedUntyped(AssetID id, AssetType type) const;
        bool IsExpected(AssetID id, const Entry& entry) const; // m_Mutex held
        // Starts a load under m_Mutex; returns the ticket identifying this attempt.
        KANS_API uint64_t                          BeginLoad(AssetID id, AssetType type);
        void                                       RunLoad(AssetID id, uint64_t ticket);
        std::variant<Ref<const Asset>, AssetError> ReadAndDecode(AssetID id, AssetType type);
        void                                       WorkerLoop();

        Ref<IAssetProvider>       m_Provider;
        const std::string         m_Target;
        const AssetLoaderRegistry m_Loaders;
        const std::function<void(const ProductRecord&, const AssetError&)> m_ProductDamaged;
        std::unordered_map<uint64_t, SourceAssetID>                        m_SourceHandles;
        std::map<std::pair<AssetType, std::string>, AssetID>               m_Paths;
        std::unordered_map<AssetPath, AssetID>                             m_Models;
        bool                                                               m_IndexedModels = false;
        std::set<std::string>                                              m_ReportedFiles;

        mutable KANS_PROFILE_LOCKABLE(std::mutex, m_Mutex, "Asset registry and load queue");
        ProfilerConditionVariable                m_Changed;
        Ref<const AssetRegistry>                 m_Registry;
        std::unordered_map<AssetID, Entry>       m_Entries;
        // Bare script handles can outlive their creator and every native consumer.
        std::unordered_map<AssetID, std::string> m_Released;
        std::set<SourceAssetID>                  m_Expected;
        std::deque<std::pair<AssetID, uint64_t>> m_Queue;
        std::vector<std::thread>                 m_Workers;
        uint64_t                                 m_NextTicket = 0;
        bool                                     m_Stopping   = false;
    };
} // namespace Kans
