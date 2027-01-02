#pragma once
#include "SceneOperations.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Scene/Entity.h"
#include <algorithm>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>
#include <yaml-cpp/yaml.h>

namespace Kans
{
    namespace SceneCommand
    {
        using J      = nlohmann::json;
        namespace fs = std::filesystem;
        using Node   = YAML::Node;
        using Change  = std::function<void(Scene&)>;
        using Journal = std::vector<Change>;
        using YamlFields::Distance;

        void Require(bool ok, std::string message);
        std::string Id(Entity e);
        std::string Contents(const fs::path& path);
        bool ProjectPath(const std::string& op, const J& args);
        J Page(const J& args, const std::string& key, J items);
        std::string Suggest(const std::string& word, const J& names);
        J Check(const std::string& name, const J& args, OperationAccess level);
        J ScriptFields(const fs::path& root, const J& args);

        template<class T>
        T Checked(std::variant<T, AssetError> result)
        {
            if (auto error = std::get_if<AssetError>(&result))
                throw std::invalid_argument(error->Message);
            return std::get<T>(std::move(result));
        }
        template<class Visitor>
        void WalkEntities(Scene& scene, Visitor fn)
        {
            auto visit = [&](auto&& self, Entity e, const std::string& prefix) -> void {
                const auto full = prefix + "/" + e.GetComponent<TagComponent>().Tag;
                fn(e, full);
                for (auto child : scene.GetChildren(e))
                    self(self, child, full);
            };
            for (auto root : scene.GetRootEntities())
                visit(visit, root, "");
        }
    } // namespace SceneCommand
} // namespace Kans
