#pragma once

#include <functional>
#include <nlohmann/json.hpp>
#include "KansEditorCore/HeadlessSession.h"
#include "KansEditorCore/SceneOperations.h"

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
        Batch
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
    void ServeMcp(const InvokeTool& invoke, const Output& output, std::string* client = nullptr);

    class HeadlessTools
    {
    public:
        explicit HeadlessTools(const fs::path& project, bool live, OperationAccess access = OperationAccess::Edit);
        Json Invoke(Tool tool, const Json& arguments);
        Json Scenes(Tool tool, const Json& arguments, const std::string& snapshot = {});

    private:
        Json ProjectInfo();
        Json AssetsList(const Json& arguments) const;
        Json AssetsImport(const Json& arguments);
        Json Build(const std::vector<SourceAssetID>& sources, bool force, bool verifyProducts);
        void Reload(Tool tool);
        Json LoadSceneSources(const Scene& scene);
        void SaveImportFailures() const;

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
