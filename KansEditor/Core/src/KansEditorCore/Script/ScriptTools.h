#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <filesystem>
#include "KansEditorCore/Scene/SceneHistory.h"
#include "Kans3D/Script/Scene/ScriptEntry.h"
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
    KANS_EDITOR_API std::string   LoadProject(const Path& project, const Path& assembly, bool playing, Index& sources);
    KANS_EDITOR_API void          ChangeClass(ScriptEntry& entry, const std::string& name);
    KANS_EDITOR_API const Source* FindSource(const Index& sources, const std::string& name);
    Index             Sources(const Path& project);
    std::string       Validate(const std::string& name, const Names& existing);
    KANS_EDITOR_API Names         Search(Names names, const std::string& query);
    KANS_EDITOR_API std::string Create(const Path&        project,
                                       const Path&        core,
                                       const Path&        assets,
                                       const Path&        folder,
                                       const std::string& name,
                                       const Names&       existing,
                                       std::string&       qualified);
    bool              EnsureProject(const Path& project, const Path& core);
    // Writes the engine folder of this computer into Directory.Build.props beside the project, which git ignores, so that
    // the project file is the same on every computer. Returns the reason when it did not, or nothing. A read-only project
    // is left as it is. `changed` gets the names of the files that were written.
    KANS_EDITOR_API std::string
                    PointToEngine(const Path& project, const Path& core, std::vector<std::string>* changed = nullptr);
    // Makes the project compile the C# files of the asset folder too. Returns the error, or nothing.
    std::string       IncludeAssets(const Path& project, const Path& assets);
    // Whether the folder of the script project or the asset folder holds C# files.
    KANS_EDITOR_API bool HasSourceFiles(const Path& project, const Path& assets);
    // Creates the script project for the files that are there; without any it starts with the example
    // (file name and code). Returns the error, or nothing.
    KANS_EDITOR_API std::string CreateProject(const Path&        project,
                                              const Path&        core,
                                              const Path&        assets,
                                              const std::string& exampleFile,
                                              const std::string& example);
    // Whether a script field of the type ("Kans.AudioSource", "Game.Door") can hold something of the entity. `classes`: the
    // script classes of that type and the ones derived from it.
    KANS_EDITOR_API bool CanReference(Entity entity, const std::string& type, const Names& classes);
    // The scripts of the entity that such a field can hold; none for a component of the engine.
    KANS_EDITOR_API std::vector<const ScriptEntry*>
                    ReferencedScripts(Entity entity, const std::string& type, const Names& classes);
    KANS_EDITOR_API std::vector<UUID> DropTargets(Entity row, const std::vector<UUID>& selection, bool inspector);
    KANS_EDITOR_API void
    Attach(Scene& scene, SceneHistory& history, const std::vector<UUID>& ids, const std::string& name, bool playing);
    KANS_EDITOR_API Names ConfigureCode(const Path& root);
} // namespace Kans::ScriptTools
