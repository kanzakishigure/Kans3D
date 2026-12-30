#pragma once

#include <functional>
#include <nlohmann/json.hpp>
#include "KansEditorCore/Agent/HeadlessSession.h"
#include "KansEditorCore/Scene/SceneOperations.h"

namespace Kans
{
    class Scene;
    class Renderer;
    class RenderAssetCache;
} // namespace Kans

namespace Kans::CLI
{
    using Json   = nlohmann::json;
    using Output = std::function<void(const Json&)>;
    namespace fs = std::filesystem;

    enum class Tool
    {
        ProjectInfo,
        AssetsList,
        AssetsImport,
        SceneValidate,
        SceneInspect,
        RenderFrame,
        Operation,
        Read,
        Write,
        Batch,
        Export,
        ExportRun
    };

    struct ToolDefinition
    {
        Tool        Id;
        const char* Name;
        const char* Description;
        Json        Schema;
    };

    const std::vector<ToolDefinition>& Definitions();
    const ToolDefinition&              Definition(Tool tool);
    void                               CheckArguments(const ToolDefinition& tool, const Json& arguments);
    Json                               Error(std::string code, std::string message, const fs::path& path = {});

    // Transport and tool definitions depend only on this backend call.
    using InvokeTool = std::function<Json(Tool, const Json&)>;
    // Called on the owner thread until the export coordinator has joined its worker.
    using PendingExport = std::function<Json(bool)>;
    using BeginExport   = std::function<PendingExport(const std::string&, const Json&)>;
    void
    ServeMcp(const BeginExport& begin, const InvokeTool& invoke, const Output& output, std::string* client = nullptr);

    class HeadlessTools
    {
    public:
        explicit HeadlessTools(const fs::path& project, bool live, OperationAccess access = OperationAccess::Edit);
#ifdef _WIN32
        PendingExport StartExport(const std::string& name, const Json& args);
#endif
        Json Invoke(Tool tool, const Json& arguments);
        Json Scenes(Tool tool, const Json& arguments, const std::string& snapshot = {}, Json drafts = {});

    private:
        Json ProjectInfo();
        Json AssetsList(const Json& arguments) const;
        Json Build(const std::vector<SourceAssetID>& sources, const Json& request = Json::object());
        void Reload(Tool tool);
        Json LoadSceneSources(const Scene& scene);
        void SaveImportFailures() const;

        std::weak_ptr<void>                  m_Export;
        Json                                 m_ExportProject;
        HeadlessSession                      m_Session;
        std::shared_ptr<AssetManager>        m_Assets;
        std::shared_ptr<Renderer>            m_Renderer;
        std::shared_ptr<RenderAssetCache>    m_RenderCache;
        SceneOperations                      m_Operations;
        OperationAccess                      m_Access;
        bool                                 m_Live;
        std::map<SourceAssetID, std::string> m_ImportFailures;
        std::map<SourceAssetID, std::string> m_SourceRevisions;
    };
} // namespace Kans::CLI
