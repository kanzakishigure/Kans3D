#include "KansEditorCore/MaterialThumbnailCache.h"
#include "KansEditorCore/ViewportClient.h"
#include "Kans3D/Scene/AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Renderer/RenderWorld.h"
#include <stb_image.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <future>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "Kans3D/Asset/AssetRegistry.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Core/Log/Log.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../../Kans3D/vendor/GLFW/deps/stb_image_write.h"

namespace Kans
{
    namespace
    {
        namespace fs            = std::filesystem;
        constexpr uint32_t Card = 128, Detail = 256;
        constexpr int      RenderBudget = 2;
        struct Image
        {
            uint32_t             Size = 0;
            std::vector<uint8_t> Pixels;
        };

        std::string ThumbnailDigest(const std::string& value)
        {
            auto bytes = reinterpret_cast<const std::byte*>(value.data());
            return ComputeContentDigest({bytes, bytes + value.size()});
        }

        std::string Version(const AssetRegistry& registry, AssetID root, const std::string& target)
        {
            std::string                 key = "preview-v1"; // Bump when preview geometry or lighting changes.
            std::unordered_set<AssetID> visited;
            std::vector<AssetID>        pending {root};
            while (!pending.empty())
            {
                auto id = pending.back();
                pending.pop_back();
                if (!visited.insert(id).second)
                    continue;
                key += "/" + id.ToString();
                if (auto product = registry.Find(id, target))
                {
                    key += ":" + product->Location.ContentDigest;
                    auto& deps = product->Metadata.Dependencies;
                    std::sort(deps.begin(), deps.end());
                    pending.insert(pending.end(), deps.begin(), deps.end());
                }
            }
            return ThumbnailDigest(key);
        }

        fs::path File(const fs::path& directory, const std::string& version, uint32_t size)
        {
            return directory / (version + "-" + std::to_string(size) + ".png");
        }

        // stb_image ignores PNG checksums. Reject damaged chunks even when
        // their compressed stream still happens to decode.
        bool ValidChunks(std::vector<uint8_t>& png)
        {
            auto word = [&](size_t i) {
                return (uint32_t(png[i]) << 24) | (uint32_t(png[i + 1]) << 16) | (uint32_t(png[i + 2]) << 8) |
                       png[i + 3];
            };
            size_t pos = 8;
            while (pos + 12 <= png.size())
            {
                const size_t length = word(pos);
                if (pos + 12 + length > png.size() ||
                    stbiw__crc32(png.data() + pos + 4, int(length + 4)) != word(pos + 8 + length))
                    return false;
                pos += length + 12;
            }
            return pos == png.size();
        }

        // One FIFO for reads, writes and pruning. A later publication cannot race
        // an earlier write, and shutdown drains pending writes before restart.
        class Disk
        {
        public:
            Disk() : Worker([this] { Run(); }) {}
            ~Disk()
            {
                {
                    std::lock_guard lock(Mutex);
                    Stop = true;
                }
                Wake.notify_one();
                Worker.join();
            }
            std::future<Image> Submit(std::function<Image()> work)
            {
                std::packaged_task<Image()> task([this, work = std::move(work)] {
                    try
                    {
                        return work();
                    }
                    catch (const std::exception& error)
                    {
                        Warn(error.what());
                        return Image {};
                    }
                });
                auto                        result = task.get_future();
                {
                    std::lock_guard lock(Mutex);
                    Queue.push_back(std::move(task));
                }
                Wake.notify_one();
                return result;
            }

            Image Read(const fs::path& path, uint32_t size)
            {
                if (!fs::exists(path))
                    return {};
                std::ifstream input(path, std::ios::binary | std::ios::ate);
                input.exceptions(std::ios::failbit | std::ios::badbit);
                const auto length = input.tellg();
                if (length > 0 && length <= 1024 * 1024)
                {
                    std::vector<uint8_t> png(static_cast<size_t>(length));
                    input.seekg(0);
                    input.read(reinterpret_cast<char*>(png.data()), length);
                    int w, h, channels;
                    if (ValidChunks(png) && stbi_info_from_memory(png.data(), int(length), &w, &h, &channels) &&
                        w == size && h == size && channels == 4)
                    {
                        if (auto pixels = stbi_load_from_memory(png.data(), int(length), &w, &h, &channels, 4))
                        {
                            Image result {size, {pixels, pixels + size * size * 4}};
                            stbi_image_free(pixels);
                            return result;
                        }
                    }
                }
                input.close();
                Warn("Corrupt material thumbnail");
                fs::remove(path);
                return {};
            }

            void Write(const fs::path& directory, const std::string& version, const Image& image)
            {
                fs::create_directories(directory);
                const auto    path = File(directory, version, image.Size);
                std::ofstream out(path, std::ios::binary);
                auto          append = [](void* context, void* bytes, int count) {
                    static_cast<std::ofstream*>(context)->write(static_cast<char*>(bytes), count);
                };
                const int  side    = int(image.Size);
                const bool encoded = stbi_write_png_to_func(append, &out, side, side, 4, image.Pixels.data(), side * 4);
                out.close();
                if (!encoded || !out)
                {
                    Warn("Cannot write material thumbnail");
                    fs::remove(path);
                    return;
                }
                for (const auto& old : fs::directory_iterator(directory))
                    if (old.path().extension() == ".png" &&
                        old.path().filename().u8string().compare(0, version.size(), version) != 0)
                        fs::remove(old.path());
            }

        private:
            void Warn(const char* reason)
            {
                if (!Warned)
                    CORE_WARN("Material thumbnail cache: {}", reason);
                Warned = true;
            }
            void Run()
            {
                for (;;)
                {
                    std::packaged_task<Image()> job;
                    {
                        std::unique_lock lock(Mutex);
                        Wake.wait(lock, [&] { return Stop || !Queue.empty(); });
                        if (Queue.empty())
                            return;
                        job = std::move(Queue.front());
                        Queue.pop_front();
                    }
                    job();
                }
            }
            std::mutex                              Mutex;
            std::condition_variable                 Wake;
            std::deque<std::packaged_task<Image()>> Queue;
            bool                                    Stop = false, Warned = false;
            std::thread                             Worker;
        };

        struct Entry
        {
            AssetID            ID;
            fs::path           Directory;
            std::string        Version;
            Ref<Texture2D>     Texture, CardTexture;
            uint32_t           Size = 0, Wanted = Card, Probed = 0;
            uint32_t           RetryDelay = 0;
            bool               Visible    = false;
            bool               Prefab = false, Empty = false, Broken = false;
            std::future<Image> Loading;
        };
    } // namespace

    struct MaterialThumbnailCache::State
    {
        fs::path                              Root;
        Statistics                            Counts;
        std::unordered_map<AssetID, Entry>    Entries;
        std::unordered_map<fs::path, AssetID> Paths;
        std::deque<Entry*>                    Preload, Visible;
        bool                                  Prune = false;
        Disk                                  Files;
        Scope<ViewportClient>                 Client;
        EditorCamera                          Camera;
        AssetID                               Pending;
        bool                                  AllowPrefab = true;

        void Advance(Entry& entry, int& budget, int& uploads, const Render& render)
        {
            if (entry.Size >= entry.Wanted || !uploads)
                return;
            Image image;
            if (entry.Loading.valid())
            {
                if (entry.Loading.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    return;
                image = entry.Loading.get();
            }
            if (image.Pixels.empty() && entry.Probed < entry.Wanted)
            {
                ++Counts.DiskRequests;
                entry.Probed = entry.Wanted;
                entry.Loading =
                    Files.Submit([this, dir = entry.Directory, version = entry.Version, size = entry.Wanted] {
                        auto result = Files.Read(File(dir, version, size), size);
                        if (size == Card && result.Pixels.empty())
                            return Files.Read(File(dir, version, Detail), Detail);
                        return result;
                    });
                return;
            }
            if (image.Pixels.empty())
            {
                if (entry.RetryDelay)
                {
                    --entry.RetryDelay;
                    return;
                }
                if (!budget || (entry.Prefab && (!AllowPrefab || (Pending.IsValid() && Pending != entry.ID))))
                    return;
                if (entry.Prefab)
                    AllowPrefab = false;
                --budget;
                ++Counts.Renders;
                image = {entry.Wanted, render(entry.ID, entry.Wanted)};
                if (entry.Empty || entry.Broken)
                {
                    entry.Texture.reset();
                    entry.CardTexture.reset();
                    entry.Size = Detail;
                    return;
                }
                if (image.Pixels.size() != size_t(image.Size) * image.Size * 4)
                {
                    // Waiting on asset publication must not monopolize the budget.
                    entry.RetryDelay = entry.Prefab ? 0 : 2;
                    return;
                }
                ++Counts.DiskRequests;
                Files.Submit([this, dir = entry.Directory, version = entry.Version, image] {
                    Files.Write(dir, version, image);
                    return Image {};
                });
            }
            --uploads;
            TextureData data;
            data.Width = data.Height = image.Size;
            data.Format              = TexturePixelFormat::RGBA8;
            data.ColorSpace          = TextureColorSpace::Linear;
            const auto bytes         = reinterpret_cast<const std::byte*>(image.Pixels.data());
            data.Mips                = {{std::vector<std::byte>(bytes, bytes + image.Pixels.size())}};
            auto uploaded            = Texture2D::CreateFromProduct(data);
            if (auto texture = std::get_if<Ref<Texture2D>>(&uploaded))
            {
                if (entry.Size == Card)
                    entry.CardTexture = std::move(entry.Texture);
                entry.Texture = *texture;
                entry.Size    = image.Size;
            }
            else
                entry.Probed = 0;
        }
    };

    MaterialThumbnailCache::MaterialThumbnailCache(fs::path cacheDirectory) : m_State(CreateScope<State>())
    {
        m_State->Root = cacheDirectory / "Thumbnails" / "Materials";
    }
    MaterialThumbnailCache::~MaterialThumbnailCache() = default;

    void MaterialThumbnailCache::Publish(const AssetRegistry&                  registry,
                                         const std::vector<EditorAssetChoice>& choices,
                                         const std::string&                    target)
    {
        auto& state = *m_State;
        state.Visible.clear();
        state.Preload.clear();
        state.Paths.clear();
        auto previous = std::move(state.Entries);
        state.Entries.clear();
        for (const auto& choice : choices)
        {
            ++state.Counts.SourceVisits;
            if (!HasThumbnail(choice.Type) || !choice.Imported)
                continue;
            if (!choice.SourcePath.empty())
                state.Paths.emplace(choice.SourcePath, choice.ID);
            auto& entry     = state.Entries[choice.ID];
            entry.ID        = choice.ID;
            entry.Prefab    = choice.Type == AssetType::Prefab;
            entry.Directory = state.Root / ThumbnailDigest(choice.ID.ToString());
            entry.Version   = Version(registry, choice.ID, target);
            auto old        = previous.find(choice.ID);
            if (old != previous.end() && old->second.Version == entry.Version)
                entry = std::move(old->second);
            else if (old != previous.end())
                // A new version: keep showing the previous picture until the new one is loaded or rendered.
                entry.Texture = old->second.CardTexture ? old->second.CardTexture : old->second.Texture;
            entry.Visible = false;
            // An effect is only started to show it.
            if (entry.Size < entry.Wanted && choice.Type == AssetType::Material)
                state.Preload.push_back(&entry);
        }
        state.Pending = {};
        state.Prune = true;
    }

    Ref<Texture2D> MaterialThumbnailCache::Get(const fs::path& file, uint32_t size)
    {
        auto& paths = m_State->Paths;
        auto  found = paths.find(file);
        if (found == paths.end())
        {
            ++m_State->Counts.DiskRequests;
            std::error_code error;
            const auto      canonical = fs::weakly_canonical(file, error);
            const auto      source    = error ? paths.end() : paths.find(canonical);
            const AssetID   id        = source == paths.end() ? AssetID {} : source->second;
            found                     = paths.emplace(file, id).first;
        }
        return Get(found->second, size);
    }

    Ref<Texture2D> MaterialThumbnailCache::Get(AssetID id, uint32_t size)
    {
        auto found = m_State->Entries.find(id);
        if (found == m_State->Entries.end())
            return {};
        auto&      entry  = found->second;
        const auto bucket = size <= Card ? Card : Detail;
        if (entry.Size < bucket)
        {
            entry.Wanted = std::max(entry.Wanted, bucket);
            if (!entry.Visible)
            {
                entry.Visible = true;
                m_State->Visible.push_back(&entry);
            }
        }
        return bucket == Card && entry.CardTexture ? entry.CardTexture : entry.Texture;
    }

    void MaterialThumbnailCache::Update(bool settled, const Render& render, bool allowPrefabs)
    {
        auto& state  = *m_State;
        int   budget = RenderBudget, uploads = 4;
        state.AllowPrefab = allowPrefabs;
        if (state.Pending.IsValid())
        {
            auto item = state.Entries.find(state.Pending);
            if (item == state.Entries.end() || !item->second.Visible)
                state.Pending = {};
        }
        for (auto entry : state.Visible)
            state.Advance(*entry, budget, uploads, render);
        if (settled && state.Prune)
        {
            std::unordered_set<fs::path> live;
            for (const auto& item : state.Entries)
                live.insert(item.second.Directory);
            ++state.Counts.DiskRequests;
            state.Files.Submit([root = state.Root, live = std::move(live)] {
                if (fs::exists(root))
                    for (const auto& item : fs::directory_iterator(root))
                        if (IsContentDigest(item.path().filename().u8string()) && !live.count(item.path()))
                            fs::remove_all(item.path());
                return Image {};
            });
            state.Prune = false;
        }
        if (settled)
        {
            // Round robin so a product still waiting on dependencies cannot stall the queue.
            size_t count = std::min<size_t>(state.Preload.size(), 8);
            while (count-- && budget && uploads)
            {
                auto entry = state.Preload.front();
                state.Preload.pop_front();
                if (!entry->Visible)
                    state.Advance(*entry, budget, uploads, render);
                if (entry->Size < entry->Wanted)
                    state.Preload.push_back(entry);
            }
        }
        state.Counts.VisiblePending = false;
        for (auto entry : state.Visible)
        {
            state.Counts.VisiblePending |= entry->Size < entry->Wanted;
            entry->Visible = false;
        }
        state.Visible.clear();
    }

    bool MaterialThumbnailCache::Broken(const fs::path& file) const
    {
        auto path = m_State->Paths.find(file);
        if (path == m_State->Paths.end())
            return false;
        auto entry = m_State->Entries.find(path->second);
        return entry != m_State->Entries.end() && entry->second.Broken;
    }

    std::vector<uint8_t> MaterialThumbnailCache::RenderPrefab(AssetManager& assets, AssetID id, uint32_t size)
    {
        auto& state  = *m_State;
        auto& client = state.Client;
        auto  fail   = [&](const std::string& reason) {
            state.Pending = {};
            auto& entry   = state.Entries.at(id);
            entry.Empty   = reason.empty();
            entry.Broken  = !entry.Empty;
            if (entry.Broken && Log::GetCoreLogger())
                CORE_WARN("Prefab thumbnail {}: {}", id.ToString(), reason);
            return std::vector<uint8_t> {};
        };
        if (state.Pending != id)
        {
            if (client && client->HasPendingSnapshot() && !client->PollSnapshot())
                return {};
            auto scene = CreateRef<Scene>();
            scene->SetPrefabAssetManager(&assets);
            scene->GetRenderWorld().SetAssetManager(&assets);
            auto result = InstantiatePrefabChecked(*scene, id, 0);
            if (auto error = std::get_if<AssetError>(&result))
                return fail(error->Message);
            scene->UpdateBounds();
            const auto bounds = scene->GetWorldBounds(std::get<Entity>(result));
            if (!bounds.IsValid() || scene->GetMeshEntities().empty())
                return fail({});
            if (!client)
            {
                client = CreateScope<ViewportClient>();
                client->SetAssetManager(&assets);
                GridSettings grid;
                grid.Enabled = false;
                client->SetGrid(grid);
                client->UseProjectSpotShadows = false;
                client->SetQuality(ScalabilityTier::Low);
            }
            DirLight sun;
            sun.Color     = glm::vec3(1);
            sun.Intensity = 3;
            sun.Dirction  = glm::normalize(glm::vec3(-0.6f, -1.f, -0.45f));
            scene->GetRenderWorld().SetProceduralLights({}, sun);
            scene->GetRenderWorld().Environment.emplace().Map.clear();
            client->SetScene(scene, {}, true);
            client->Resize({size, size});
            state.Camera.SetViewportSize(size, size);
            state.Camera.SetRotation(0.65f, -0.35f);
            state.Camera.Focus(bounds.Center(), bounds.Radius());
            state.Pending = id;
        }
        if (client->HasPendingSnapshot())
        {
            auto shot = client->PollSnapshot();
            if (!shot)
                return {};
            state.Pending = {};
            if (shot->Width == size && shot->Height == size)
                return std::move(shot->Pixels);
            return {};
        }
        client->RenderEditor(state.Camera, "Prefab thumbnail");
        if (!client->GetRenderError().Message().empty())
            return fail(client->GetRenderError().Message());
        if (!client->IsWaitingForAssets() && !client->RequestSnapshot())
            return fail("Cannot read the preview image");
        return {};
    }

    MaterialThumbnailCache::Statistics MaterialThumbnailCache::Stats() const { return m_State->Counts; }
} // namespace Kans
