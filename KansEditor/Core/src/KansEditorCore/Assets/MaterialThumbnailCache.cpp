#include "KansEditorCore/Assets/MaterialThumbnailCache.h"
#include <stb_image.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <future>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include "Kans3D/Asset/AssetRegistry.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Renderer/Preview/MaterialPreviewRenderer.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"
#include "KansEditorCore/Viewport/ViewportClient.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../../../Kans3D/vendor/GLFW/deps/stb_image_write.h"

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

        struct PrefabPicture
        {
            Bounds                              Frame;
            std::vector<RenderWorld::DrawProxy> Draws;
            std::vector<ViewSprite>             Sprites;
            std::string                         Error;
        };

        PrefabPicture PreparePicture(AssetManager& assets, AssetID id)
        {
            PrefabPicture picture;
            try
            {
                Scene scene;
                scene.SetPrefabAssetManager(&assets);
                auto result = InstantiatePrefabChecked(scene, id, 0);
                if (auto error = std::get_if<AssetError>(&result))
                {
                    picture.Error = error->Message;
                    return picture;
                }
                std::vector<Entity> pending {std::get<Entity>(result)};
                while (!pending.empty())
                {
                    auto node = pending.back();
                    pending.pop_back();
                    auto children = scene.GetChildren(node);
                    pending.insert(pending.end(), children.begin(), children.end());
                    if (!node.HasComponent<SpriteRendererComponent>())
                        continue;
                    const auto& card = node.GetComponent<SpriteRendererComponent>();
                    // Work on the temporary preview scene only. Remove failed parts
                    // before computing bounds so they cannot shrink the remaining model.
                    auto missing = [&](const AssetError& error) {
                        if (Log::GetCoreLogger())
                            CORE_WARN("Prefab thumbnail {}: {}", id.ToString(), error.Message);
                        node.RemoveComponent<SpriteRendererComponent>();
                    };
                    if (card.Material.IsValid())
                    {
                        auto material = assets.Load<MaterialDataAsset>(card.Material);
                        if (const auto* error = std::get_if<AssetError>(&material))
                        {
                            missing(*error);
                            continue;
                        }
                    }
                    auto texture = card.Texture;
                    if (card.Sprite.IsValid())
                    {
                        auto frame = assets.Load<SpriteAsset>(card.Sprite);
                        if (const auto* error = std::get_if<AssetError>(&frame))
                        {
                            missing(*error);
                            continue;
                        }
                        texture = std::get<Ref<const SpriteAsset>>(frame)->Texture;
                    }
                    if (texture.IsValid())
                    {
                        auto image = assets.Load<TextureAsset>(texture);
                        if (const auto* error = std::get_if<AssetError>(&image))
                        {
                            missing(*error);
                            continue;
                        }
                    }
                }
                scene.UpdateBounds();
                picture.Frame = scene.GetWorldBounds(std::get<Entity>(result));
                if (picture.Frame.IsValid())
                {
                    auto& world = scene.GetRenderWorld();
                    world.Synchronize(false);
                    picture.Draws = world.CollectDraws();
                    world.CollectSprites(picture.Sprites, {}, nullptr);
                    // Text can give a meshless prefab valid bounds. Cache its icon without preparing shaders.
                    if (picture.Draws.empty() && picture.Sprites.empty())
                        return picture;
                    std::set<AssetID> materials;
                    for (const auto& sprite : picture.Sprites)
                        if (sprite.Material.IsValid())
                            materials.insert(sprite.Material);
                    for (auto& draw : picture.Draws)
                    {
                        draw.RenderCustomDepth = false;
                        if (draw.Material.IsValid())
                            materials.insert(draw.Material);
                    }
                    // Adjacent opaque sections can share one instanced draw even when their bounds touch.
                    bool opaque = true;
                    for (auto material : materials)
                    {
                        auto source = assets.Load<MaterialDataAsset>(material);
                        if (auto error = std::get_if<AssetError>(&source))
                        {
                            picture.Error = error->Message;
                            return picture;
                        }
                        const auto& data = std::get<Ref<const MaterialDataAsset>>(source)->GetData();
                        opaque &= IsStandardShader(data.Shader) && data.Render.AlphaMode == MaterialAlphaMode::Opaque;
                    }
                    if (opaque)
                        std::stable_sort(picture.Draws.begin(), picture.Draws.end(), [](const auto& a, const auto& b) {
                            return std::tie(a.Mesh, a.Section, a.Material) < std::tie(b.Mesh, b.Section, b.Material);
                        });
                    MaterialPreviewRenderer::PrepareMeshShaders();
                }
            }
            catch (const std::exception& error)
            {
                picture.Error = error.what();
            }
            return picture;
        }

        std::string ThumbnailDigest(const std::string& value)
        {
            auto bytes = reinterpret_cast<const std::byte*>(value.data());
            return ComputeContentDigest(bytes, value.size());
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
        std::shared_ptr<Renderer>             RendererModule;
        std::shared_ptr<RenderAssetCache>     Assets;
        std::shared_ptr<EnvironmentLighting>  Environment;
        Scope<MaterialPreviewRenderer>        Preview;
        ViewportReadback                      Readback;
        std::future<PrefabPicture>            Preparing;
        PrefabPicture                         Picture;
        size_t                                Uploaded = 0;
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

    MaterialThumbnailCache::MaterialThumbnailCache(fs::path                             cacheDirectory,
                                                   std::shared_ptr<EnvironmentLighting> environment) :
        m_State(CreateScope<State>())
    {
        m_State->Environment = std::move(environment);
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
            if (entry.Prefab)
                entry.Version = ThumbnailDigest("prefab-v4/" + entry.Version);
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
        auto  fail   = [&](const std::string& reason) {
            state.Pending = {};
            auto& entry   = state.Entries.at(id);
            entry.Empty   = reason.empty();
            entry.Broken  = !entry.Empty;
            if (entry.Broken && Log::GetCoreLogger())
                CORE_WARN("Prefab thumbnail {}: {}", id.ToString(), reason);
            return std::vector<uint8_t> {};
        };
        try
        {
            if (!state.Preview)
            {
                state.RendererModule = Renderer::Acquire();
                state.Assets         = state.RendererModule->AcquireAssetCache(assets);
                state.Preview =
                    CreateScope<MaterialPreviewRenderer>(state.RendererModule, state.Assets, state.Environment);
            }
            auto& device = *state.RendererModule->GetDevice();
            if (state.Readback.Pending())
            {
                auto shot = state.Readback.Poll(device);
                if (!shot)
                    return {};
                if (state.Pending == id && shot->Width == size && shot->Height == size)
                {
                    state.Pending = {};
                    return std::move(shot->Pixels);
                }
                state.Pending = {};
            }
            if (state.Preparing.valid())
            {
                if (state.Preparing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    return {};
                auto picture = state.Preparing.get();
                if (state.Pending == id)
                {
                    if (!picture.Error.empty() || (picture.Draws.empty() && picture.Sprites.empty()))
                        return fail(picture.Error);
                    state.Picture  = std::move(picture);
                    state.Uploaded = 0;
                }
            }
            if (state.Pending != id)
            {
                state.Preparing = std::async(std::launch::async, PreparePicture, std::ref(assets), id);
                state.Pending   = id;
                return {};
            }
            if (!state.Assets->PrepareStandardShader())
                return {};
            auto& picture = state.Picture;
            if (!picture.Draws.empty() || !picture.Sprites.empty())
            {
                auto preparations = state.Assets->PrepareAsyncMaterials();
                // Bound upload work independently of picture count. Continue with the next section next frame.
                for (int budget = 8; budget && state.Uploaded < picture.Draws.size(); --budget)
                {
                    const auto& draw = picture.Draws[state.Uploaded++];
                    state.Assets->GetMesh(draw.Mesh);
                    if (auto bindings = state.Assets->GetMaterialBindings(draw.Material))
                        if (auto shader = state.Assets->GetShader(bindings->Shader))
                            state.Assets->GetMaterialGroup(*shader, *bindings, nullptr, 0, nullptr, true);
                }
                if (state.Uploaded < picture.Draws.size())
                    return {};
                state.Preview->SetMeshes(std::move(picture.Draws), std::move(picture.Sprites));
                state.Camera.SetViewportSize(size, size);
                state.Camera.SetRotation(0.65f, -0.35f);
                state.Camera.Focus(picture.Frame.Center(), picture.Frame.Radius());
            }
            RenderCamera camera;
            camera.camera     = state.Camera;
            camera.viewMatrix = state.Camera.GetViewMatrix();
            camera.Position   = state.Camera.GetPosition();
            auto        image = state.Preview->RenderMeshes(camera, {size, size});
            const auto& error = state.Preview->GetViewTarget().GetError().Message();
            if (!error.empty())
                return fail(error);
            if (image.Complete && !state.Readback.Request(device, image.Target))
                return fail("Cannot read the preview image");
            return {};
        }
        catch (const std::exception& error)
        {
            return fail(error.what());
        }
    }

    MaterialThumbnailCache::Statistics MaterialThumbnailCache::Stats() const { return m_State->Counts; }
} // namespace Kans
