#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include "SceneHistory.h"

namespace YAML
{
    class Node;
}
namespace Kans
{
    enum class OperationAccess
    {
        Read,
        Edit,
        Run
    };
    struct SceneDocument
    {
        Ref<Scene> Current;

        struct Step
        {
            std::string                              Label;
            uint64_t                                 Version;
            std::vector<std::function<void(Scene&)>> Changes;
        };
        std::deque<Step> Undo, Redo;
        uint64_t         Version = 0, Saved = 0, Next = 1;
        bool             Dirty() const { return New || Version != Saved; }
        void             ClearHistory()
        {
            Undo.clear();
            Redo.clear();
            Version = Saved = 0;
        }

        std::filesystem::path File;
        std::string           Baseline;
        bool                  New = false;
    };
    class SceneOperations
    {
    public:
        using Json = nlohmann::json;
        explicit SceneOperations(std::filesystem::path root, OperationAccess level = OperationAccess::Edit);
        std::function<Json()> AssetRows;
        std::filesystem::path AssetDirectory;
        static bool           EntityReference(const std::string& path);
        static Json           ToJson(const YAML::Node& node, const std::string& path);
        static const Json&    Catalog();
        Json                  Call(const std::string& name, const Json& args);
        static Json Apply(SceneDocument& document, const std::string& name, const Json& args, OperationAccess level);
        Ref<Scene>  Preview() const;

    private:
        std::filesystem::path                Root;
        OperationAccess                      Level;
        std::map<std::string, SceneDocument> Documents;
        std::string                          Selected;
    };
} // namespace Kans
