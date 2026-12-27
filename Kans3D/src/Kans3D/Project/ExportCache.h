#pragma once
#include "ProjectFile.h"

namespace YAML
{
    class Node;
}

namespace Kans
{
    // Exclusive to the project coordinator. Only observations from this process
    // enter the export cache. Never seed it with digests supplied by a catalog.
    struct ExportCache
    {
        static ExportCache& For(Project& project)
        {
            if (!project.m_ExportCache)
                project.m_ExportCache = CreateScope<ExportCache>();
            return *project.m_ExportCache;
        }

        using Path = std::filesystem::path;
        struct Discovery
        {
            SourceAssetID                      ID;
            std::string                        Digest, Importer, Environment;
            uint32_t                           Version;
            std::map<std::string, std::string> Settings;
            ImportInputs                       Inputs;
            std::map<SourceAssetID, Path>      Nested;
            std::map<Path, std::string>        Files;
            std::map<std::string, Path>        ShaderRoots;
            Path                               Root;
        };
        FileDigestCache                                                       Digests;
        std::map<Path, Discovery>                                             Discoveries;
        std::map<Path, std::pair<std::string, Ref<const YAML::Node>>>         Documents;
        std::map<Path, std::string>                                           Skies;
        std::pair<std::string, ProjectFile>                                   Settings;
        Path                                                                  ProjectPath;
        std::map<AssetID, std::pair<std::string, std::map<AssetID, AssetID>>> MeshParts;
    };
} // namespace Kans
