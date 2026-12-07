#pragma once

#include <functional>
#include <nlohmann/json.hpp>
#include "KansEditorCore/HeadlessSession.h"

namespace Kans
{
    class Scene;
}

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
        RenderFrame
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
    void ServeMcp(const InvokeTool& invoke, const Output& output);

    class HeadlessTools
    {
    public:
        explicit HeadlessTools(const fs::path& project, bool live);
        Json Invoke(Tool tool, const Json& arguments);

    private:
        Json ProjectInfo() const;
        Json AssetsList(const Json& arguments) const;
        Json AssetsImport(const Json& arguments);
        Json Scenes(Tool tool, const Json& arguments);
        Json Build(const std::vector<SourceAssetID>& sources, bool force);
        void Reload(Tool tool);
        Json LoadSceneSources(const Scene& scene);
        void SaveImportFailures() const;

        HeadlessSession                      m_Session;
        bool                                 m_Live;
        std::map<SourceAssetID, std::string> m_ImportFailures;
        std::map<SourceAssetID, std::string> m_SourceRevisions;
    };
} // namespace Kans::CLI
