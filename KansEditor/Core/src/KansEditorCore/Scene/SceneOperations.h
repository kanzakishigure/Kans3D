#pragma once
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
    std::optional<AssetError> SavePrefabDocument(Scene& scene, EditorAssetImportService& imports,
                                                 const std::filesystem::path& file, const std::string& disk,
                                                 const std::string& text);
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
        explicit SceneOperations(std::filesystem::path root, OperationAccess level = OperationAccess::Edit);
        ~SceneOperations();
        // Each call advances at most one simulated frame. Destroy to cancel.
        using TestStep = std::function<bool(Json&)>;
        static TestStep BeginTests(Scene& source, std::filesystem::path root,
                                   std::filesystem::path file, Json args);
        static Json RunTests(Scene& source, const std::filesystem::path& root,
                             const std::filesystem::path& file, const Json& args);
        static Json Stats(const ScenePlaySession& play, const Json& args);
        static Json LogRead(const Json& args);
        static Json WithLog(Json result, uint64_t& position);
        static Json NewScript(const std::filesystem::path& project, const Json& args);
        static Json BuildReport(const ScriptBuild::Result& build, bool loaded, const std::string& error, Scene* scene = nullptr);
        static Json PlayState(const ScenePlaySession& play, const std::string& scene);
        static Json UIStack(ScenePlaySession& play, const Json& args);
        static Json Input(ScenePlaySession& play, const Json& args, std::shared_ptr<void> owner);
        static Json Observe(ScenePlaySession& play, Scene& scene, const std::string& initial,
                            const std::string& op, const Json& args, Json* pending = nullptr);
        static void Advance(ScenePlaySession& play, Scene& scene, int frames);

        static bool                    IsUIFile(const std::string& op);
        static Json                    UIFile(const std::filesystem::path&                             directory,
                                              const std::string&                                       op,
                                              const Json&                                              args,
                                              AssetManager*                                            assets,
                                              const std::function<bool(const std::filesystem::path&)>& dirty = {},
                                              AssetDocuments*                                          shared = nullptr);
        std::function<AssetManager*()> GameAssets;
        std::function<Json()> AssetRows;
        std::filesystem::path AssetDirectory;
        AssetDocuments AssetEdits;
        static bool           EntityReference(const std::string& path);
        static Json           ToJson(const YAML::Node& node, const std::string& path);
        static std::string    ComponentKey(std::type_index type);
        static std::string    UnpackReason(Scene& scene, Entity root, bool complete);
        static const Json&    Catalog();
#ifdef _WIN32
        static struct ExportRequest ExportOptions(const std::filesystem::path& file,
                                                  const std::string&           operation,
                                                  const Json&                  args,
                                                  OperationAccess              access);
        struct ExportEditorState    ExportState() const;
        void                        PrepareExportScripts();
#endif
        static Json           Discover(const Json& catalog, const std::string& name, const Json& args, bool fullAccess);
        static Json           Guide(const Json& catalog, const Json& args, bool fullAccess);
        Json                  Call(const std::string& name, const Json& args);
        static Json                    Uses(const std::filesystem::path&         root,
                                            const std::filesystem::path&         assets,
                                            const std::map<std::string, Scene*>& open,
                                            const Json&                          args,
                                            const std::function<Json()>&         assetRows);
        static Json Apply(SceneDocument& document, const std::string& name, const Json& args, OperationAccess level);
        static Json Apply(Scene&                       scene,
                          SceneHistory&                history,
                          const std::string&           name,
                          const Json&                  args,
                          OperationAccess              level,
                          const std::function<Json()>& assetRows = {},
                          const std::function<void()>& publish   = {},
                          const AssetDocuments*        documents = nullptr,
                          const std::string&           undoLabel = {});
        Ref<Scene> Preview() const;
        Ref<Scene> RunningScene() const;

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
