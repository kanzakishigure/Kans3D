#pragma once
#include "SceneCommandArguments.h"

namespace Kans
{
    namespace SceneCommand
    {
        std::string IndexedPath(std::string path);
        std::string Pattern(std::string path);
        std::string Kind(const std::string& path);
        int Base(const std::string& path);
        J ScriptEnvelope(const Node& node, const std::string& pattern);
        J ScriptValue(J value);
        bool IsSortingLayer(const std::string& path);
        J Value(const Node& n, const std::string& path = "");
        Node Encode(const J& j);
        Node Field(Node n, const std::string& path);
        Node Row(Entity e);
        Node Settings(Scene& scene);
        J Describe(const J& v, std::string path = "");
    } // namespace SceneCommand
} // namespace Kans
