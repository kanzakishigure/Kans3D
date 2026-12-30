#include "kspch.h"
#include "ScriptTools.h"
#include "Kans3D/Tiles/Tilemap.h"
#include "Kans3D/Core/FileSystem/ToolOutput.h"
#include "Kans3D/Script/ScriptEngine.h"
#include <hb.h>
#include <fstream>
#include <map>
#include "Kans3D/Animation/DeformationComponents.h"
#include "Kans3D/Physics/Scene/PhysicsComponents.h"
#include "Kans3D/Physics/TwoD/PhysicsComponents2D.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/UI/UIComponents.h"
namespace Kans::ScriptTools
{
    namespace fs = std::filesystem;
    namespace
    {
        std::string           Xml(std::string value);
        constexpr const char* ScriptAssemblyName = "GameScripts";
        // References the engine API and its class-registry generator next to the editor. KansScriptCoreDir comes from
        // Directory.Build.props (LocalProps) or the command line (dotnet build -p:KansScriptCoreDir=...).
        std::string ProjectFile()
        {
            return "<Project Sdk=\"Microsoft.NET.Sdk\">\n"
                   "  <PropertyGroup>\n"
                   "    <TargetFramework>net10.0</TargetFramework>\n"
                   "    <Nullable>enable</Nullable>\n"
                   "    <DebugType Condition=\"'$(Configuration)' == 'Debug'\">embedded</DebugType>\n"
                   "    <EmitCompilerGeneratedFiles>true</EmitCompilerGeneratedFiles>\n"
                   "    <CompilerGeneratedFilesOutputPath>obj/KansSources</CompilerGeneratedFilesOutputPath>\n"
                   "    <IsAotCompatible>true</IsAotCompatible>\n"
                   "    <AssemblyName>" +
                   std::string(ScriptAssemblyName) +
                   "</AssemblyName>\n"
                   "  </PropertyGroup>\n"
                   "  <ItemGroup>\n"
                   "    <Compile Remove=\"obj/KansSources/**/*.cs\" />\n"
                   "    <Reference Include=\"ScriptCore\">\n"
                   "      <HintPath>$(KansScriptCoreDir)/ScriptCore.dll</HintPath>\n"
                   "      <Private>false</Private>\n"
                   "    </Reference>\n"
                   "    <Analyzer Include=\"$(KansScriptCoreDir)/KansScriptCore.Generators.dll\" />\n"
                   "  </ItemGroup>\n"
                   "</Project>\n";
        }

        constexpr const char* LocalPropsMark = "Written by Kans3D when it opens the project";
        // The settings of this computer. A build finds only the closest file of this name: it goes on with the next above.
        std::string LocalProps(const std::filesystem::path& engineScripts)
        {
            return "<Project>\n"
                   "  <!-- " +
                   std::string(LocalPropsMark) +
                   ": the engine on this computer. Do not share this file. -->\n"
                   "  <PropertyGroup>\n"
                   "    <KansOuterProps>$([MSBuild]::GetPathOfFileAbove('Directory.Build.props', "
                   "'$(MSBuildThisFileDirectory)../'))</KansOuterProps>\n"
                   "    <KansScriptCoreDir Condition=\"'$(KansScriptCoreDir)' == ''\">" +
                   Xml(engineScripts.generic_u8string()) +
                   "</KansScriptCoreDir>\n"
                   "  </PropertyGroup>\n"
                   "  <Import Project=\"$(KansOuterProps)\" Condition=\"'$(KansOuterProps)' != ''\" />\n"
                   "</Project>\n";
        }

        std::string Xml(std::string value)
        {
            std::string result;
            for (char ch : value)
            {
                if (ch == '&')
                    result += "&amp;";
                else if (ch == '<')
                    result += "&lt;";
                else if (ch == '"')
                    result += "&quot;";
                else
                    result += ch;
            }
            return result;
        }
        std::string Short(const std::string& name) { return name.substr(name.rfind('.') + 1); }
        std::string Lower(std::string text)
        {
            for (auto& ch : text)
                ch = char(std::tolower((unsigned char)ch));
            return text;
        }
        std::string Read(const Path& file)
        {
            std::ifstream input(file, std::ios::binary);
            return {std::istreambuf_iterator<char>(input), {}};
        }
    } // namespace
    std::string LoadProject(const Path& project, const Path& assembly, bool playing, Index& sources)
    {
        const bool loaded = playing ? ScriptEngine::ReloadAppAssembly() : ScriptEngine::LoadAppAssembly(assembly);
        if (!loaded)
            return "Script load failed: " + ScriptEngine::GetLastError();
        sources = Sources(project);
        return {};
    }

    void ChangeClass(ScriptEntry& entry, const std::string& name)
    {
        if (entry.ClassName == name)
            return;
        entry.ClassName = name;
        entry.Fields.clear();
        entry.Patch = entry.OverrideEnabled = false;
    }

    const Source* FindSource(const Index& sources, const std::string& name)
    {
        for (const auto& source : sources)
            if (source.Name == name)
                return &source;
        return nullptr;
    }

    Index Sources(const Path& project)
    {
        std::ifstream input(project.parent_path() /
                            "obj/KansSources/KansScriptCore.Generators/Kans.Generators.SourceIndex/Classes.g.cs");
        Index         result;
        std::string   row;
        while (std::getline(input, row))
        {
            auto start = row.find("//");
            if (start == row.npos)
                continue;
            std::istringstream fields(row.substr(start + 2));
            Source             source {};
            std::string        file;
            if (std::getline(fields, source.Name, '\t') && fields >> source.Line >> source.Base &&
                fields.get() == '\t' && std::getline(fields, file))
            {
                source.File = fs::u8path(file);
                result.push_back(source);
            }
        }
        std::stable_sort(result.begin(), result.end(), [](auto& x, auto& y) { return x.Base > y.Base; });
        return result;
    }
    std::string Validate(const std::string& name, const Names& existing)
    {
        if (name.empty())
            return "Enter a class name";
        static const std::string keywords =
            " abstract as base bool break byte case catch char checked class const continue decimal default delegate "
            "do double else enum event explicit extern false finally fixed float for foreach goto if implicit in int "
            "interface internal is lock long namespace new null object operator out override params private protected "
            "public readonly ref return sbyte sealed short sizeof stackalloc static string struct switch this throw "
            "true try typeof uint ulong unchecked unsafe ushort using virtual void volatile while __arglist __makeref "
            "__reftype __refvalue record required file scoped var dynamic nint nuint unmanaged notnull ";
        if (name.find(' ') == name.npos && keywords.find(" " + name + " ") != keywords.npos)
            return "Reserved C# keyword";
        if (name == "Start" || name == "Update")
            return "Name conflicts with a script method";
        auto buffer = hb_buffer_create();
        hb_buffer_add_utf8(buffer, name.data(), int(name.size()), 0, -1);
        unsigned count;
        auto     chars = hb_buffer_get_glyph_infos(buffer, &count);
        bool     valid = count != 0;
        for (unsigned i = 0; i < count; ++i)
        {
            auto cp  = chars[i].codepoint;
            auto cat = hb_unicode_general_category(hb_unicode_funcs_get_default(), cp);
            if (cp == '_' ||
                (cat >= HB_UNICODE_GENERAL_CATEGORY_LOWERCASE_LETTER &&
                 cat <= HB_UNICODE_GENERAL_CATEGORY_UPPERCASE_LETTER) ||
                cat == HB_UNICODE_GENERAL_CATEGORY_LETTER_NUMBER)
                continue;
            if (i && (cat == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK ||
                      cat == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK ||
                      cat == HB_UNICODE_GENERAL_CATEGORY_DECIMAL_NUMBER ||
                      cat == HB_UNICODE_GENERAL_CATEGORY_CONNECT_PUNCTUATION))
                continue;
            valid = false;
            break;
        }
        hb_buffer_destroy(buffer);
        if (!valid)
            return "Invalid C# identifier. Start with a letter or underscore";
        for (auto& type : existing)
            if (Short(type) == name)
                return "Class already exists";
        return {};
    }
    Names Search(Names names, const std::string& query)
    {
        auto q    = Lower(query);
        auto rank = [&](const std::string& type) {
            auto n   = Lower(Short(type));
            auto pos = n.find(q);
            return n == q ? 0 : pos == 0 ? 1 : pos != n.npos ? 2 : Lower(type).find(q) != n.npos ? 3 : 4;
        };
        names.erase(std::remove_if(names.begin(), names.end(), [&](auto& n) { return rank(n) == 4; }), names.end());
        std::sort(names.begin(), names.end(), [&](auto& x, auto& y) {
            return std::make_tuple(rank(x), Short(x), x) < std::make_tuple(rank(y), Short(y), y);
        });
        return names;
    }
    bool CanReference(Entity entity, const std::string& type, const Names& classes)
    {
        using Test = bool (*)(Entity);
        // The names of the C# components, where one stands for several native ones too.
        static const std::map<std::string, std::vector<Test>> native = [] {
            std::map<std::string, std::vector<Test>> r;
#define KANS_REFERENCE(Name, Type) r["Kans." #Name].push_back([](Entity e) { return e.HasComponent<Type>(); });
            KANS_REFERENCE(ScriptComponent, ScriptComponent)
            KANS_REFERENCE(Script, ScriptComponent)
            KANS_REFERENCE(TimelinePlayer, TimelinePlayerComponent)
            KANS_REFERENCE(CharacterController, CharacterControllerComponent)
            KANS_REFERENCE(Joint, JointComponent)
            KANS_REFERENCE(Rigidbody, RigidBodyComponent)
            KANS_REFERENCE(Rigidbody2D, RigidBody2DComponent)
            KANS_REFERENCE(BoxCollider2D, BoxCollider2DComponent)
            KANS_REFERENCE(CircleCollider2D, CircleCollider2DComponent)
            KANS_REFERENCE(CapsuleCollider2D, CapsuleCollider2DComponent)
            KANS_REFERENCE(PolygonCollider2D, PolygonCollider2DComponent)
            KANS_REFERENCE(EdgeCollider2D, EdgeCollider2DComponent)
            KANS_REFERENCE(Area2D, Area2DComponent)
            KANS_REFERENCE(Joint2D, Joint2DComponent)
            KANS_REFERENCE(CharacterController2D, CharacterController2DComponent)
            KANS_REFERENCE(BoxCollider, BoxColliderComponent)
            KANS_REFERENCE(SphereCollider, SphereColliderComponent)
            KANS_REFERENCE(CapsuleCollider, CapsuleColliderComponent)
            KANS_REFERENCE(MeshCollider, MeshColliderComponent)
            KANS_REFERENCE(Collider, BoxColliderComponent)
            KANS_REFERENCE(Collider, SphereColliderComponent)
            KANS_REFERENCE(Collider, CapsuleColliderComponent)
            KANS_REFERENCE(Collider, MeshColliderComponent)
            KANS_REFERENCE(ParticleSystem, ParticleSystemComponent)
            KANS_REFERENCE(Ragdoll, RagdollComponent)
            KANS_REFERENCE(Vehicle, VehicleComponent)
            KANS_REFERENCE(ForceField, ForceFieldComponent)
            KANS_REFERENCE(WindZone, WindZoneComponent)
            KANS_REFERENCE(Cloth, ClothComponent)
            KANS_REFERENCE(SpringBone, SpringBoneComponent)
            KANS_REFERENCE(MotionCollider, MotionColliderComponent)
            KANS_REFERENCE(Animator, AnimatorComponent)
            KANS_REFERENCE(AudioSource, AudioSourceComponent)
            KANS_REFERENCE(AudioListener, AudioListenerComponent)
            KANS_REFERENCE(AudioReverbZone, AudioReverbZoneComponent)
            KANS_REFERENCE(MusicSetPlayer, MusicSetPlayerComponent)
            KANS_REFERENCE(Camera, CameraComponent)
            KANS_REFERENCE(DirectionalLight, DirLightComponent)
            KANS_REFERENCE(PointLight, PointLightComponent)
            KANS_REFERENCE(SpotLight, SpotLightComponent)
            KANS_REFERENCE(Light2D, Light2DComponent)
            KANS_REFERENCE(ShadowCaster2D, ShadowCaster2DComponent)
            KANS_REFERENCE(AreaLight, AreaLightComponent)
            KANS_REFERENCE(Light, DirLightComponent)
            KANS_REFERENCE(Light, PointLightComponent)
            KANS_REFERENCE(Light, SpotLightComponent)
            KANS_REFERENCE(Light, AreaLightComponent)
            KANS_REFERENCE(MeshRenderer, MeshComponent)
            KANS_REFERENCE(MeshRenderer, EditableMeshComponent)
            KANS_REFERENCE(VideoPlayer, VideoPlayerComponent)
            KANS_REFERENCE(Volume, VolumeComponent)
            KANS_REFERENCE(ReflectionProbe, ReflectionProbeComponent)
            KANS_REFERENCE(IrradianceVolume, IrradianceVolumeComponent)
            KANS_REFERENCE(FogVolume, FogVolumeComponent)
            KANS_REFERENCE(IK, IKComponent)
            KANS_REFERENCE(ShapeKeys, ShapeKeysComponent)
            KANS_REFERENCE(AimConstraint, AimConstraintComponent)
            KANS_REFERENCE(MultiParentConstraint, MultiParentConstraintComponent)
            KANS_REFERENCE(PoseDriver, PoseDriverComponent)
            KANS_REFERENCE(SurfaceAnchor, SurfaceAnchorComponent)
            KANS_REFERENCE(GeometryCache, GeometryCacheComponent)
            KANS_REFERENCE(MaterialParameterDrivers, MaterialParameterDriversComponent)
            KANS_REFERENCE(TextRenderer, TextComponent)
            KANS_REFERENCE(Line, LineComponent)
            KANS_REFERENCE(Trail, TrailComponent)
            KANS_REFERENCE(SpriteRenderer, SpriteRendererComponent)
            KANS_REFERENCE(Tilemap, TilemapComponent)
            KANS_REFERENCE(SpriteAnimator, SpriteAnimatorComponent)
            KANS_REFERENCE(UIScreenComponent, UIScreenComponent)
            KANS_REFERENCE(UIWorldComponent, UIWorldComponent)
            KANS_REFERENCE(UISurfaceComponent, UIScreenComponent)
            KANS_REFERENCE(UISurfaceComponent, UIWorldComponent)
            KANS_REFERENCE(VisualComponent, TextComponent)
            KANS_REFERENCE(VisualComponent, SpriteRendererComponent)
            KANS_REFERENCE(VisualComponent, UIScreenComponent)
            KANS_REFERENCE(VisualComponent, UIWorldComponent)
#undef KANS_REFERENCE
            return r;
        }();
        if (const auto at = native.find(type); at != native.end())
            return std::any_of(at->second.begin(), at->second.end(), [&](Test owns) { return owns(entity); });
        if (type.rfind("Kans.", 0) == 0)
            return true; // An entity, its transform, any component.
        return !ReferencedScripts(entity, type, classes).empty();
    }
    std::vector<const ScriptEntry*> ReferencedScripts(Entity entity, const std::string& type, const Names& classes)
    {
        std::vector<const ScriptEntry*> scripts;
        if (entity.HasComponent<ScriptComponent>() && (type == "Kans.Script" || type.rfind("Kans.", 0) != 0))
            for (const auto& script : entity.GetComponent<ScriptComponent>().Entries)
                if (type == "Kans.Script" || script.ClassName == type ||
                    std::find(classes.begin(), classes.end(), script.ClassName) != classes.end())
                    scripts.push_back(&script);
        return scripts;
    }
    bool EnsureProject(const Path& project, const Path& core)
    {
        std::error_code ec;
        if (fs::exists(project, ec))
            return fs::is_regular_file(project, ec);
        fs::create_directories(project.parent_path(), ec);
        if (ec || SaveToolText(project, ProjectFile(), true))
            return false;
        (void)PointToEngine(project, core); // Opening the scripts of the project says why when it could not.
        return true;
    }
    std::string PointToEngine(const Path& project, const Path& core, std::vector<std::string>* changed)
    {
        const auto      props = project.parent_path() / "Directory.Build.props";
        std::error_code ec;
        const auto      access = fs::status(project, ec).permissions();
        if (ec || (access & fs::perms::owner_write) == fs::perms::none)
            return {};
        const auto written = [&](const Path& file) {
            if (changed)
                changed->push_back(file.filename().u8string());
        };
        const bool      exists  = fs::exists(props, ec);
        const auto      current = Read(props), wanted = LocalProps(core);
        if (exists && current.find(LocalPropsMark) == current.npos)
        {
            if (current.find("KansScriptCoreDir") != current.npos)
                return {}; // The project says itself where the engine is.
            return props.u8string() + " is not written by the editor and is left as it is. Builds outside of the editor "
                                      "need the property KansScriptCoreDir with the folder " +
                   core.u8string();
        }
        // An unchanged file keeps its time: it counts as an input of the script build.
        if (current != wanted)
        {
            if (auto failure = SaveToolText(props, wanted, !exists))
                return failure->Message;
            written(props);
        }
        const auto ignore = project.parent_path() / ".gitignore";
        auto       rules  = Read(ignore);
        if (("\n" + rules).find("\nDirectory.Build.props") == rules.npos)
        {
            if (rules.empty())
                rules = "bin/\nobj/\n";
            else if (rules.back() != '\n')
                rules += '\n';
            if (auto failure = SaveToolText(ignore, rules + "Directory.Build.props\n"))
                return failure->Message;
            written(ignore);
        }
        // Earlier editors wrote the folder into the project file.
        auto       xml   = Read(project);
        const auto start = xml.find("<KansScriptCoreDir Condition=\"'$(KansScriptCoreDir)' == ''\">");
        const std::string close = "</KansScriptCoreDir>";
        const auto stop = start == xml.npos ? xml.npos : xml.find(close, start);
        if (stop != xml.npos)
        {
            const auto line = xml.find_last_not_of(" \t", start - 1) + 1;
            auto       next = stop + close.size();
            if (xml.compare(next, 2, "\r\n") == 0)
                next += 2;
            else if (xml.compare(next, 1, "\n") == 0)
                ++next;
            xml.erase(line, next - line);
            if (auto failure = SaveToolText(project, xml))
                return failure->Message;
            written(project);
        }
        return {};
    }
    std::string IncludeAssets(const Path& project, const Path& assets)
    {
        if (assets.empty() || assets == project.parent_path())
            return {};
        std::ifstream input(project, std::ios::binary);
        std::string   xml(std::istreambuf_iterator<char>(input), {});
        input.close();
        auto prefix   = Xml(assets.lexically_relative(project.parent_path()).generic_u8string()) + "/";
        auto glob     = prefix + "**/*.cs";
        auto oldItem  = "<Compile Include=\"" + glob + "\" />";
        auto previous = xml.find(oldItem);
        if (xml.find(glob) == xml.npos || previous != xml.npos)
        {
            auto end = xml.rfind("</Project>");
            if (end == xml.npos)
                return "Invalid script project";
            auto excludes = prefix + "**/bin/**;" + prefix + "**/obj/**";
            auto scripts  = project.parent_path().lexically_relative(assets);
            if (!scripts.empty() && *scripts.begin() != "..")
                excludes += ";" + prefix + Xml(scripts.generic_u8string()) + "/**/*.cs";
            auto item = "<Compile Include=\"" + glob + "\" Exclude=\"" + excludes + "\" />";
            if (previous != xml.npos)
                xml.replace(previous, oldItem.size(), item);
            else
                xml.insert(end, "  <ItemGroup>\n    " + item + "\n  </ItemGroup>\n");
            if (auto failure = SaveToolText(project, xml))
                return failure->Message;
        }
        return {};
    }
    bool HasSourceFiles(const Path& project, const Path& assets)
    {
        for (const auto& root : {project.parent_path(), assets})
        {
            std::error_code ec;
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            {
                const auto name = it->path().filename();
                if (name == "bin" || name == "obj")
                    it.disable_recursion_pending();
                else if (name.extension() == ".cs" && it->is_regular_file(ec))
                    return true;
            }
        }
        return false;
    }
    std::string CreateProject(const Path&        project,
                              const Path&        core,
                              const Path&        assets,
                              const std::string& exampleFile,
                              const std::string& example)
    {
        const bool sources = HasSourceFiles(project, assets);
        if (!EnsureProject(project, core))
            return "Cannot write " + project.u8string();
        if (!sources && SaveToolText(project.parent_path() / fs::u8path(exampleFile), example, true))
            return "Cannot write " + (project.parent_path() / fs::u8path(exampleFile)).u8string();
        return IncludeAssets(project, assets);
    }
    std::string Create(const Path&        project,
                       const Path&        core,
                       const Path&        assets,
                       const Path&        folder,
                       const std::string& name,
                       const Names&       existing,
                       std::string&       qualified)
    {
        auto error = Validate(name, existing);
        if (!error.empty())
            return error;
        std::error_code ec;
        auto            file = folder / fs::u8path(name + ".cs");
        if (fs::exists(file, ec))
            return "File already exists";
        if (!EnsureProject(project, core))
            return "Cannot create script project";
        std::ifstream input(project, std::ios::binary);
        std::string   xml(std::istreambuf_iterator<char>(input), {});
        input.close();
        auto                       ns    = project.stem().u8string();
        constexpr std::string_view tag   = "<RootNamespace>";
        auto                       start = xml.find(tag);
        if (start != xml.npos)
        {
            start += tag.size();
            auto end = xml.find("</RootNamespace>", start);
            if (end == xml.npos)
                return "Invalid RootNamespace";
            ns = xml.substr(start, end - start);
            ns.erase(0, ns.find_first_not_of(" \t\r\n"));
            ns.erase(ns.find_last_not_of(" \t\r\n") + 1);
        }
        if (folder != project.parent_path())
            if (error = IncludeAssets(project, assets); !error.empty())
                return error;
        qualified = ns.empty() ? name : ns + "." + name;
        auto code = (ns.empty() ? std::string() : "namespace " + ns + ";\n\n") + "public class " + name +
                    " : global::Kans.Script\n{\n    public float Speed = 1f;\n\n    protected override void Start()\n    {\n    }\n\n    protected "
                    "override void Update()\n    {\n        Transform.Rotate(new global::Kans.Vector3(0, Speed * global::Kans.Time.DeltaTime, 0));\n    }\n}\n";
        if (SaveToolText(file, code, true))
            return "Cannot create script file";
        return {};
    }
    std::vector<UUID> DropTargets(Entity row, const std::vector<UUID>& selection, bool inspector)
    {
        if (inspector)
            return selection;
        if (row)
            return {row.GetUUID()};
        return {};
    }
    void
    Attach(Scene& scene, SceneHistory& history, const std::vector<UUID>& ids, const std::string& name, bool playing)
    {
        bool changed = false;
        for (auto id : ids)
            if (auto entity = scene.GetEntityByUUID(id))
            {
                changed = true;
                if (!entity.HasComponent<ScriptComponent>())
                    entity.AddComponent<ScriptComponent>();
                entity.PatchComponent<ScriptComponent>([&](auto& scripts) { scripts.Entries.push_back({name}); });
            }
        if (changed && !playing)
            history.Record(scene);
    }
} // namespace Kans::ScriptTools
