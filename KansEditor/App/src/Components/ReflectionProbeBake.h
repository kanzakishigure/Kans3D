#pragma once
#include <charconv>
#include <deque>
#include <functional>
#include "Kans3D/Renderer/View/RenderWorld.h"
#include <filesystem>
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Scene/Entity.h"

namespace Kans::ProbeBake
{
    namespace fs = std::filesystem;

    inline fs::path Folder(const fs::path& scene)
    {
        return scene.parent_path() / (scene.stem().u8string() + "_BuiltData") / "ReflectionProbes";
    }
    inline fs::path VolumeFolder(const fs::path& scene) { return Folder(scene).parent_path() / "IrradianceVolumes"; }
    inline void     QueueLighting(RenderWorld&      world,
                                  bool              reflections,
                                  bool              volumes,
                                  UUID              only,
                                  std::deque<UUID>& probes,
                                  std::deque<UUID>& grids)
    {
        if (reflections)
            for (auto& probe : world.CollectProbes())
                if (probe.Settings.Mode == ReflectionProbeMode::Baked && (!only || probe.Id == only))
                    probes.push_back(probe.Id);
        if (volumes)
            for (auto& v : world.CollectVolumes())
                if (v.Settings.Mode == IrradianceVolumeMode::Baked && (!only || v.Id == only))
                    grids.push_back(v.Id);
    }
    inline bool BeginVolumes(std::deque<UUID>& probes, std::deque<UUID>& volumes)
    {
        if (!probes.empty() || volumes.empty())
            return false;
        probes.swap(volumes);
        return true;
    }
    inline fs::path Product(const fs::path& folder, UUID id)
    {
        return folder / (std::to_string(uint64_t(id)) + ".ktex");
    }
    inline void SaveBytes(const fs::path& path, const std::vector<std::byte>& bytes)
    {
        fs::create_directories(path.parent_path());
        auto staging = path;
        staging += "." + std::to_string(uint64_t(UUID())) + ".tmp";
        auto result = WriteProductFile(staging, bytes);
        if (auto error = std::get_if<AssetError>(&result))
            throw std::runtime_error(error->Message);
        std::error_code error;
        RenameWithRetry(staging, path, error);
        if (error)
        {
            fs::remove(staging);
            throw std::runtime_error(error.message());
        }
    }
    inline void Save(const fs::path& path, const TextureData& data)
    {
        auto encoded = EncodeTextureProduct(data);
        if (auto error = std::get_if<AssetError>(&encoded))
            throw std::runtime_error(error->Message);
        SaveBytes(path, std::get<std::vector<std::byte>>(encoded));
    }
    // Keep the last published file until the editor importer acknowledges replacement.
    inline std::function<void()> RollbackFor(const fs::path& path)
    {
        if (!fs::exists(path))
            return [path] { fs::remove(path); };
        auto old = ReadProductFile(path);
        if (auto error = std::get_if<AssetError>(&old))
            throw std::runtime_error(error->Message);
        return [path, previous = std::get<std::vector<std::byte>>(std::move(old))] { SaveBytes(path, previous); };
    }
    // Keep every published item reversible until both phases have completed.
    template<class Component>
    inline void
    Remember(std::function<void()>& rollback, const std::weak_ptr<Scene>& owner, Entity entity, const fs::path& path)
    {
        auto  file      = RollbackFor(path);
        auto& component = entity.GetComponent<Component>();
        rollback        = [prior = std::move(rollback),
                           file  = std::move(file),
                           owner,
                           id        = entity.GetUUID(),
                           asset     = component.Baked,
                           signature = component.BakeSignature] {
            file();
            if (auto scene = owner.lock())
            {
                auto target = scene->GetEntityByUUID(id);
                if (target && target.HasComponent<Component>())
                    target.PatchComponent<Component>([&](auto& value) {
                        value.Baked = asset;
                        value.BakeSignature = signature;
                    });
            }
            if (prior)
                prior();
        };
    }
    inline void RemoveOrphans(Scene& scene, const fs::path& folder, bool volume = false)
    {
        for (const auto& file : fs::directory_iterator(folder))
        {
            if (!file.is_regular_file() || file.is_symlink() || file.path().extension() != ".ktex")
                continue;
            const auto stem = file.path().stem().string();
            uint64_t id = 0;
            auto parsed = std::from_chars(stem.data(), stem.data() + stem.size(), id);
            if (parsed.ec != std::errc() || parsed.ptr != stem.data() + stem.size() || std::to_string(id) != stem)
                continue;
            auto entity = scene.GetEntityByUUID(UUID(id));
            if (!entity || !(volume ? entity.HasComponent<IrradianceVolumeComponent>() : entity.HasComponent<ReflectionProbeComponent>()))
                fs::remove(file.path());
        }
    }
    inline void Assign(Scene& scene, UUID id, AssetID asset, uint64_t signature)
    {
        auto entity = scene.GetEntityByUUID(id);
        if (entity && entity.HasComponent<ReflectionProbeComponent>())
            entity.PatchComponent<ReflectionProbeComponent>([&](auto& probe) {
                probe.Baked = asset;
                probe.BakeSignature = signature;
            });
    }
    inline void AssignVolume(Scene& scene, UUID id, AssetID asset, uint64_t signature)
    {
        auto entity = scene.GetEntityByUUID(id);
        if (entity && entity.HasComponent<IrradianceVolumeComponent>())
            entity.PatchComponent<IrradianceVolumeComponent>([&](auto& probe) {
                probe.Baked = asset;
                probe.BakeSignature = signature;
            });
    }
}
