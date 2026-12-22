#pragma once
#include <filesystem>
#include "SceneHistory.h"
#include "Kans3D/Script/ScriptEntry.h"
namespace Kans::ScriptTools
{
    using Path  = std::filesystem::path;
    using Names = std::vector<std::string>;
    struct Source
    {
        std::string Name;
        Path        File;
        int         Line;
        bool        Base;
    };
    using Index = std::vector<Source>;
    std::string       LoadProject(const Path& project, const Path& assembly, bool playing, Index& sources);
    void              ChangeClass(ScriptEntry& entry, const std::string& name);
    const Source*     FindSource(const Index& sources, const std::string& name);
    Index             Sources(const Path& project);
    std::string       Validate(const std::string& name, const Names& existing);
    Names             Search(Names names, const std::string& query);
    std::string       Create(const Path&        project,
                             const Path&        core,
                             const Path&        assets,
                             const Path&        folder,
                             const std::string& name,
                             const Names&       existing,
                             std::string&       qualified);
    bool              EnsureProject(const Path& project, const Path& core);
    std::vector<UUID> DropTargets(Entity row, const std::vector<UUID>& selection, bool inspector);
    void
    Attach(Scene& scene, SceneHistory& history, const std::vector<UUID>& ids, const std::string& name, bool playing);
    Names ConfigureCode(const Path& root);
} // namespace Kans::ScriptTools
