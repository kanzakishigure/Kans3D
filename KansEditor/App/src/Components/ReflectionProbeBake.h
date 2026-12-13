#pragma once
#include <charconv>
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
    inline fs::path Product(const fs::path& folder, UUID id)
    {
        return folder / (std::to_string(uint64_t(id)) + ".ktex");
    }
    inline void Save(const fs::path& path, const TextureData& data)
    {
        auto encoded = EncodeTextureProduct(data);
        if (auto error = std::get_if<AssetError>(&encoded))
            throw std::runtime_error(error->Message);
        fs::create_directories(path.parent_path());
        auto staging = path;
        staging += "." + std::to_string(uint64_t(UUID())) + ".tmp";
        auto result = WriteProductFile(staging, std::get<std::vector<std::byte>>(encoded));
        if (auto error = std::get_if<AssetError>(&result))
            throw std::runtime_error(error->Message);
        std::error_code error;
        fs::rename(staging, path, error);
        if (error)
        {
            fs::remove(staging);
            throw std::runtime_error(error.message());
        }
    }
    inline void RemoveOrphans(Scene& scene, const fs::path& folder)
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
            if (!entity || !entity.HasComponent<ReflectionProbeComponent>())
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
}
