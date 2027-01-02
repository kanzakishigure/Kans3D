#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include <functional>
#include <map>
#include <typeindex>
#include <nlohmann/json.hpp>
#include "SceneHistory.h"
#include "KansEditorCore/Assets/AssetDocuments.h"
#include "Kans3D/Scene/Runtime/ScenePlaySession.h"
#include "Kans3D/Script/ScriptBuild.h"

namespace YAML
{
    class Node;
}
namespace Kans
{
    KANS_EDITOR_API std::optional<AssetError> SavePrefabDocument(Scene&                       scene,
                                                                 EditorAssetImportService&    imports,
                                                                 const std::filesystem::path& file,
                                                                 const std::string&           disk,
                                                                 const std::string&           text);
    class AudioEngine;
    enum class OperationAccess
    {
        Read,
        Edit,
        Run,
        All
    };
    struct SceneDocument
    {
        Ref<Scene> Current;

        SceneHistory History;
        bool         Dirty() const { return New || History.IsModified(); }
        void         ClearHistory() { History = {}; }

        std::filesystem::path File;
        std::string           Baseline;
        bool                  New = false;
    };
    class SceneOperations
    {
    public:
        using Json = nlohmann::json;
        explicit KANS_EDITOR_API SceneOperations(std::filesystem::path root,
                                                 OperationAccess       level = OperationAccess::Edit);
        KANS_EDITOR_API ~SceneOperations();
        // Each call advances at most one simulated frame. Destroy to cancel.
        using TestStep = std::function<bool(Json&)>;
        static KANS_EDITOR_API TestStep BeginTests(Scene&                source,
                                                   std::filesystem::path root,
                                                   std::filesystem::path file,
                                                   Json                  args);
        static KANS_EDITOR_API Json     RunTests(Scene&                       source,
                                                 const std::filesystem::path& root,
                                                 const std::filesystem::path& file,
                                                 const Json&                  args);
        static KANS_EDITOR_API Json     Stats(const ScenePlaySession& play, const Json& args);
        static KANS_EDITOR_API Json     LogRead(const Json& args);
        static KANS_EDITOR_API Json     WithLog(Json result, uint64_t& position);
        static KANS_EDITOR_API Json     NewScript(const std::filesystem::path& project, const Json& args);
        static KANS_EDITOR_API Json     BuildReport(const ScriptBuild::Result& build,
                                                    bool                       loaded,
                                                    const std::string&         error,
                                                    Scene*                     scene = nullptr);
        static KANS_EDITOR_API Json     PlayState(const ScenePlaySession& play, const std::string& scene);
        static KANS_EDITOR_API Json     UIStack(ScenePlaySession& play, const Json& args);
        static KANS_EDITOR_API Json     Input(ScenePlaySession& play, const Json& args, std::shared_ptr<void> owner);
        static KANS_EDITOR_API Json     Observe(ScenePlaySession&  play,
                                                Scene&             scene,
                                                const std::string& initial,
                                                const std::string& op,
                                                const Json&        args,
                                                Json*              pending = nullptr);
        static KANS_EDITOR_API void     Advance(ScenePlaySession& play, Scene& scene, int frames);

        static KANS_EDITOR_API bool    IsUIFile(const std::string& op);
        static KANS_EDITOR_API Json    UIFile(const std::filesystem::path&                             directory,
                                              const std::string&                                       op,
                                              const Json&                                              args,
                                              AssetManager*                                            assets,
                                              const std::function<bool(const std::filesystem::path&)>& dirty = {},
                                              AssetDocuments*                                          shared = nullptr);
        std::function<AssetManager*()> GameAssets;
        std::function<Json()> AssetRows;
        std::filesystem::path AssetDirectory;
        AssetDocuments AssetEdits;
        static KANS_EDITOR_API bool    EntityReference(const std::string& path);
        static KANS_EDITOR_API std::string FieldKind(const std::string& path);
        static KANS_EDITOR_API Json    ToJson(const YAML::Node& node, const std::string& path);
        static KANS_EDITOR_API std::string ComponentKey(std::type_index type);
        static KANS_EDITOR_API std::string UnpackReason(Scene& scene, Entity root, bool complete);
        static KANS_EDITOR_API const Json& Catalog();
#ifdef _WIN32
        static KANS_EDITOR_API struct ExportRequest ExportOptions(const std::filesystem::path& file,
                                                                  const std::string&           operation,
                                                                  const Json&                  args,
                                                                  OperationAccess              access);
        KANS_EDITOR_API struct ExportEditorState    ExportState() const;
        KANS_EDITOR_API void                        PrepareExportScripts();
#endif
        static KANS_EDITOR_API
            Json Discover(const Json& catalog, const std::string& name, const Json& args, bool fullAccess);
        static KANS_EDITOR_API Json Guide(const Json& catalog, const Json& args, bool fullAccess);
        KANS_EDITOR_API Json        Call(const std::string& name, const Json& args);
        static KANS_EDITOR_API Json Uses(const std::filesystem::path&         root,
                                         const std::filesystem::path&         assets,
                                         const std::map<std::string, Scene*>& open,
                                         const Json&                          args,
                                         const std::function<Json()>&         assetRows);
        static KANS_EDITOR_API Json Apply(SceneDocument&     document,
                                          const std::string& name,
                                          const Json&        args,
                                          OperationAccess    level);
        static KANS_EDITOR_API Json Apply(Scene&                       scene,
                                          SceneHistory&                history,
                                          const std::string&           name,
                                          const Json&                  args,
                                          OperationAccess              level,
                                          const std::function<Json()>& assetRows = {},
                                          const std::function<void()>& publish   = {},
                                          const AssetDocuments*        documents = nullptr,
                                          const std::string&           undoLabel = {});
        KANS_EDITOR_API Ref<Scene> Preview() const;
        KANS_EDITOR_API Ref<Scene> RunningScene() const;

    private:
        std::filesystem::path                Root;
        OperationAccess                      Level;
        std::unique_ptr<AudioEngine>          Audio;
        std::map<std::string, SceneDocument> Documents;
        std::string                          Selected;
        ScenePlaySession                     Play;
        std::shared_ptr<void>                Lifetime = std::make_shared<int>(0);
        uint64_t                             LogPosition = 0;
        bool                                 OwnScripts = false;
        bool                                 BuildFailed = false;
    };
} // namespace Kans
