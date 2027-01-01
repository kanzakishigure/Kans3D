#include <algorithm>
#include <fstream>
#include <regex>
#include <set>
#include <yaml-cpp/yaml.h>
#include "PluginSettings.h"

namespace Kans
{
    namespace fs = std::filesystem;
    namespace
    {
        std::string Source(PluginTemplate kind, const std::string& name)
        {
            std::string code = "#include \"Kans3D/Plugin/PluginModule.h\"\n";
            switch (kind)
            {
                case PluginTemplate::Empty:
                    code += R"plugin(
KANS_PLUGIN_MODULE(@)
{
    // Register components and features here, before startup.
    context.OnStartup([] {});
    context.OnShutdown([] {});
}
)plugin";
                    break;
                case PluginTemplate::Component:
                    code += R"plugin(#include <charconv>
#include <imgui.h>
#include <stdexcept>

namespace @Plugin
{
    struct @Component
    {
        int Count = 1;
    };
} // namespace @Plugin

KANS_PLUGIN_MODULE(@)
{
    using namespace Kans;
    using Counter = ::@Plugin::@Component;
    ComponentRegistry registry;
    auto entry = registry.Register<Counter>("@Component", "+", "Plugins");
    entry.Serialize = [](Entity entity) {
        return std::to_string(entity.GetComponent<Counter>().Count);
    };
    entry.Deserialize = [](Entity entity, const std::string& text) {
        int count = 0;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, count);
        if (parsed.ec != std::errc {} || parsed.ptr != end)
            throw std::runtime_error("Invalid @Component count");
        if (!entity.HasComponent<Counter>())
            entity.AddComponent<Counter>();
        entity.PatchComponent<Counter>([count](Counter& value) { value.Count = count; });
    };
    entry.Draw = [](Entity entity, ComponentUI&) {
        int count = entity.GetComponent<Counter>().Count;
        if (ImGui::InputInt("Count", &count))
            entity.PatchComponent<Counter>([count](Counter& value) { value.Count = count; });
    };
    context.RegisterComponent(std::move(entry));
}
)plugin";
                    break;
                case PluginTemplate::RenderFeature:
                    code += R"plugin(#include "Kans3D/Renderer/Features/RenderFeatureOutput.h"

namespace
{
    using namespace Kans;

    class @Overlay final : public RenderFeature
    {
    public:
        bool RunsAt(RenderExtensionPoint point) const override
        {
            return point == RenderExtensionPoint::Overlay;
        }

        void AddPasses(RenderExtensionPoint, const RenderFeatureContext& context) override
        {
            context.Graph.AddPass("Plugins.@.Overlay", context.Target, [frame = context.Frame](RenderGraphContext& pass) {
                const auto output = GetRenderFeatureOutput(*frame);
                auto& sprites = output.Sprites;
                sprites.SetTarget(output.Device, output.Target);
                sprites.SetCommandList(&pass.Commands);
                sprites.BeginScene(OrthographicCamera(-1, 1, -1, 1),
                                   {false, false, RenderHardware::CompareOp::Always});
                sprites.DrawQuad(glm::vec2(0), glm::vec2(0.25f), glm::vec4(0.2f, 0.75f, 1, 1));
                sprites.EndScene();
                sprites.SetCommandList(nullptr);
                sprites.ClearTarget();
            });
        }
    };
} // namespace

KANS_PLUGIN_MODULE(@)
{
    context.RegisterRenderFeature("Plugins.@.Overlay", [] { return std::make_unique<@Overlay>(); });
}
)plugin";
                    break;
                case PluginTemplate::EditorPanel:
                    code += R"plugin(#include <imgui.h>

KANS_PLUGIN_MODULE(@)
{
    // The editor adds registered panels to its Window menu.
    context.RegisterEditorPanel({"@ Tools", [] {
        ImGui::TextUnformatted("Hello from @!");
    }});
}
)plugin";
                    break;
            }
            for (size_t pos = 0; (pos = code.find('@', pos)) != code.npos; pos += name.size())
                code.replace(pos, 1, name);
            return code;
        }

        void Write(const fs::path& file, const std::string& text)
        {
            std::ofstream output(file, std::ios::binary);
            output << text;
            output.close();
            if (!output)
                throw std::runtime_error("Cannot write " + file.u8string());
        }

        std::string Lower(std::string value)
        {
            for (auto& ch : value)
                if (ch >= 'A' && ch <= 'Z')
                    ch += 'a' - 'A';
            return value;
        }
    } // namespace

    std::string PluginSettings::ValidateName(const std::string& name) const
    {
        if (m_File.empty())
            return "Open a project first.";
        static const std::regex identifier("[A-Za-z][A-Za-z0-9_]*");
        static const std::regex reserved(
            "con|prn|aux|nul|com[1-9]|lpt[1-9]|all|all_build|zero_check|install|test|clean|package|help|edit_cache|"
            "rebuild_cache|kans3d|kanseditor|kanseditorcore");
        static const std::set<std::string> keywords = {
            "alignas",   "alignof",  "and",      "and_eq",    "asm",          "auto",          "bitand",
            "bitor",     "bool",     "break",    "case",      "catch",        "char",          "char16_t",
            "char32_t",  "class",    "compl",    "const",     "constexpr",    "const_cast",    "continue",
            "decltype",  "default",  "delete",   "do",        "double",       "dynamic_cast",  "else",
            "enum",      "explicit", "export",   "extern",    "false",        "float",         "for",
            "friend",    "goto",     "if",       "inline",    "int",          "long",          "mutable",
            "namespace", "new",      "noexcept", "not",       "not_eq",       "nullptr",       "operator",
            "or",        "or_eq",    "private",  "protected", "public",       "register",      "reinterpret_cast",
            "return",    "short",    "signed",   "sizeof",    "static",       "static_assert", "static_cast",
            "struct",    "switch",   "template", "this",      "thread_local", "throw",         "true",
            "try",       "typedef",  "typeid",   "typename",  "union",        "unsigned",      "using",
            "virtual",   "void",     "volatile", "wchar_t",   "while",        "xor",           "xor_eq",
            "near",      "far",      "min",      "max",       "small",        "interface"};
        if (!std::regex_match(name, identifier) || name.find("__") != name.npos)
            return "Start with a letter and use letters, digits and single underscores.";
        const auto key = Lower(name);
        if (keywords.count(name) || std::regex_match(key, reserved))
            return "This name is reserved. Choose another C++ name.";
        for (const auto& [other, plugin] : m_Resolution.Plugins)
        {
            if (Lower(other) == key)
                return "A plugin already uses this name.";
            for (const auto& module : plugin.Manifest.Modules)
                if (Lower(module) == key)
                    return "A module already uses this name.";
        }
        for (const auto& existing : m_Overrides)
            if (Lower(existing.first) == key)
                return "The project already refers to a plugin with this name.";
        std::error_code error;
        if (fs::exists(m_File.parent_path() / "Plugins" / name, error) || error)
            return "This folder is already in use or unavailable.";
        return {};
    }

    std::string PluginSettings::Create(const NewPlugin& plugin)
    {
        if (auto error = Load(m_File))
            return error->Message;
        const auto& name = plugin.Name;
        if (auto problem = ValidateName(name); !problem.empty())
            return problem;
        const auto      root   = m_File.parent_path() / "Plugins" / name;
        const bool      editor = plugin.Template == PluginTemplate::EditorPanel;
        std::error_code ec;
        fs::create_directories(root.parent_path(), ec);
        if (!fs::create_directory(root, ec))
            return "Cannot create " + root.u8string();
        try
        {
            YAML::Node manifest;
            manifest["Name"]             = name;
            manifest["FriendlyName"]     = name;
            manifest["Version"]          = "1.0.0";
            manifest["Description"]      = plugin.Description.empty() ? name + " plugin" : plugin.Description;
            manifest["Author"]           = plugin.Author;
            manifest["EngineVersion"]    = std::string("^") + PluginEngineVersion;
            manifest["Type"]             = editor ? "Editor" : "Runtime";
            manifest["EnabledByDefault"] = false;
            manifest["Modules"].push_back(name);
            fs::create_directory(root / "Source");
            Write(root / "Source" / (name + ".cpp"), Source(plugin.Template, name));
            Write(root / ".gitignore", "/Build/\n/Binaries/\n/.vs/\n/out/\n");
            Write(root / "CMakeLists.txt",
                  "cmake_minimum_required(VERSION 4.2)\nproject(" + name +
                      " LANGUAGES CXX)\n\nfind_package(Kans3D CONFIG REQUIRED)\nkans_plugin_module(" + name +
                      (editor ? " EDITOR" : "") + " SOURCES Source/" + name + ".cpp)\n");
            Write(root / "kansplugin.yaml", YAML::Dump(manifest) + "\n");
            if (auto error = Load(m_File))
                throw std::runtime_error(error->Message);
            const auto& created = m_Resolution.Plugins.at(name);
            if (!created.Errors.empty())
                throw std::runtime_error(created.Errors.front());
            if (auto error = SetEnabled(name, true))
                throw std::runtime_error(error->Message);
            return {};
        }
        catch (const std::exception& error)
        {
            fs::remove_all(root, ec);
            Load(m_File);
            return error.what();
        }
    }
} // namespace Kans
