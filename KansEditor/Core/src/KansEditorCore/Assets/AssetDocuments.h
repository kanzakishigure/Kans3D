#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>
#include <nlohmann/json.hpp>
#include "Kans3D/Asset/Importer/Material/MaterialSource.h"

namespace Kans
{
    namespace RenderHardware
    {
        class Device;
    }
    class AssetManager;
    class EditorAssetImportService;
    struct MaterialParameterDefinition;
    void SetVectorParameter(MaterialParameterDefinition& parameter, bool vector);
    class Scene;
    class SceneHistory;
    struct SourceChange;
    struct TimelineData;

    // The codec's canonical snapshot drives undo. The original bytes guard saves,
    // including legacy sources whose canonical representation has changed.
    struct AssetDocument
    {
        std::string              Disk, Saved, Current;
        // Keep interactive gestures in memory. Encode only when a tool reads the document or it is saved.
        using TimelineState = std::shared_ptr<const TimelineData>;
        using State         = std::variant<std::string, TimelineState>;
        std::vector<State>       Undo, Redo;
        TimelineState            Timeline;
        uint64_t                 Generation = 0;
        size_t                   HistoryLimit = 100;
        bool                     UserEdited = false;

        bool                      Dirty() const { return Timeline || Current != Saved; }
        void                      Materialize();
        void                      Record();
        void                      Reset(std::string disk, std::string snapshot);
        void                      Commit(std::string snapshot);
        void                      Step(bool redo);
        std::optional<AssetError> WriteSource(const std::filesystem::path& file, const std::string& bytes) const;
        std::optional<AssetError> Save(const std::filesystem::path& file, std::string snapshot);
        std::string               Revision() const;
    };

    class AssetDocuments;
    std::variant<bool, AssetError> CheckEditorSource(const std::filesystem::path& file, const std::string& disk);
    std::optional<AssetError>      SaveEditorSource(AssetDocuments*              sources,
                                                    const std::filesystem::path& file,
                                                    const std::string&           text,
                                                    bool                         replace = true);

    MaterialSource DeclaredValues(MaterialSource source, const MaterialSchema& schema);
    std::variant<std::filesystem::path, AssetError>
    CreateMaterialSource(const std::filesystem::path& directory, const std::string& stem, AssetID parent);

    class AssetDocuments
    {
        friend class EditorLayer;

    public:
        using Json = nlohmann::json;
        using Path = std::filesystem::path;
        static AssetDocument Recover(const Path& file, const std::string& text);
        static void ExtendCatalog(Json& catalog);
        static void CheckArguments(const std::string& op, const Json& args);
        static bool Handles(const std::string& op, const Json& args);

        EditorAssetImportService*                                                                    Imports = nullptr;
        std::function<void(const Path&, const Path&)>                                                Moved;
        std::function<Json(const Json&, const std::function<Json()>&, const std::function<void()>&)> SceneBatch;
        std::function<void(std::vector<SourceChange>&)>                                              StageScene;

        std::function<Json()>                                                    Rows;
        std::function<Path(const AssetPath&)>                                    Resolve;
        std::function<bool(const AssetPath&)>                                    ReadOnly;
        std::function<Json(const Json&)>                                         Build;
        std::function<AssetManager*()>                                           Assets;
        std::function<Json(const MaterialData&, const ShaderData*, const Json&)> Preview;
        std::function<std::shared_ptr<RenderHardware::Device>()>                 PreviewDevice;
        std::function<AssetDocument*(const Path&, bool)>                         Panel;
        std::function<void(const Path&)>                                         RefreshPanel;

        Json Call(const Path& root, Scene* scene, const std::string& op, const Json& args, bool playing);
        Json                 RunCode(const Path&        root,
                                     Scene*             scene,
                                     SceneHistory*      history,
                                     const std::string& name,
                                     const Json&        args,
                                     bool               fullAccess,
                                     bool               playing);
        bool                 HasUnsavedChanges() const
        {
            for (const auto& document : Documents)
                if (document.second.Dirty())
                    return true;
            return false;
        }
        const AssetDocument* Find(const Path& file) const;
        AssetDocument*       WorkingCopy(const Path& file, bool editing)
        {
            auto found = Documents.find(file);
            if (found != Documents.end())
                return &found->second;
            return editing ? &Documents[file] : nullptr;
        }

    private:
        struct Batch;
        struct FileEdit;
        std::map<std::string, std::shared_ptr<FileEdit>> FileHistory;
        Json                                             Apply(const Path&        root,
                                                               Scene*             scene,
                                                               const std::string& op,
                                                               const Json&        args,
                                                               Batch*             batch,
                                                               bool               playing = false);
        std::map<Path, AssetDocument> Documents;
    };
} // namespace Kans
