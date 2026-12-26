#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include "Kans3D/Asset/Importer/MaterialSource.h"

namespace Kans
{
    class AssetManager;
    class Scene;

    // The codec's canonical snapshot drives undo. The original bytes guard saves,
    // including legacy sources whose canonical representation has changed.
    struct AssetDocument
    {
        std::string              Disk, Saved, Current;
        std::vector<std::string> Undo, Redo;
        uint64_t                 Generation = 0;
        bool                     UserEdited = false;

        bool        Dirty() const { return Current != Saved; }
        void        Reset(std::string disk, std::string snapshot);
        void        Commit(std::string snapshot);
        void        Step(bool redo);
        std::optional<AssetError> Save(const std::filesystem::path& file, std::string snapshot);
        std::string Revision() const;
    };

    MaterialSource DeclaredValues(MaterialSource source, const MaterialSchema& schema);
    std::variant<std::filesystem::path, AssetError>
    CreateMaterialSource(const std::filesystem::path& directory, const std::string& stem, AssetID parent, bool unique);

    class AssetDocuments
    {
    public:
        using Json = nlohmann::json;
        using Path = std::filesystem::path;
        static void ExtendCatalog(Json& catalog);
        static bool Handles(const std::string& op, const Json& args);

        std::function<Json()>                            Rows;
        std::function<Path(const AssetPath&)>            Resolve;
        std::function<bool(const AssetPath&)>            ReadOnly;
        std::function<Json(const std::string&)>          Build;
        std::function<AssetManager*()>                   Assets;
        std::function<Json(const MaterialData&, const ShaderData*, const Json&)> Preview;
        std::function<AssetDocument*(const Path&, bool)> Panel;
        std::function<void(const Path&)>                 RefreshPanel;

        Json Call(const Path& root, Scene* scene, const std::string& op, const Json& args, bool playing);

    private:
        std::map<Path, AssetDocument> Documents;
    };
} // namespace Kans
