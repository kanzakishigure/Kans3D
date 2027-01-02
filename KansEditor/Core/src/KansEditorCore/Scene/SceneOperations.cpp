#include "SceneOperations.h"
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include "Kans3D/Renderer/View/Sorting.h"
#include <algorithm>
#include <cfloat>
#include <future>
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Audio/AudioEngine.h"
#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/ProjectFile.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/Scene/Prefab/AuthoredPrefab.h"
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Scene/Prefab/PrefabReferences.h"
#include "Kans3D/Scene/Serialization/SceneAssetReferences.h"
#include "Kans3D/Scene/Serialization/SceneSerializer.h"
#include "Kans3D/Scene/Runtime/ScriptedInput.h"
#include "Kans3D/Scene/Environment/VolumeProfile.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#include "Kans3D/UI/UIAsset.h"
#include "KansEditorCore/Audio/OfflineLevels.h"
#include "KansEditorCore/Animation/ControllerEditing.h"
#include "KansEditorCore/Assets/EditorAssetImportService.h"
#include "KansEditorCore/Agent/EditorLink.h"
#include "EntityCreation.h"
#include "KansEditorCore/Export/ExportService.h"
#include "SceneFieldTypes.h"
#include "KansEditorCore/Script/ScriptTools.h"
#include "KansEditorCore/Assets/SourceEditing.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "SceneCommandExecution.h"
#include "SceneSessionCommands.h"

namespace Kans
{
    using namespace SceneCommand;

    namespace SceneCommand
    {
        void Require(bool ok, std::string message)
        {
            if (!ok)
                throw std::invalid_argument(message);
        }

        J Page(const J& args, const std::string& key, J items)
        {
            size_t total = items.size(), offset = std::clamp<size_t>(args.value("offset", size_t(0)), 0, total);
            size_t end = std::clamp<size_t>(offset + args.value("limit", total), 0, total);
            if (offset || end < total)
                items = J(items.begin() + offset, items.begin() + end);
            return {{key, std::move(items)}, {"count", total}, {"offset", offset}, {"more", end < total}};
        }
        std::string Suggest(const std::string& word, const J& names)
        {
            std::string best;
            size_t      score = SIZE_MAX;
            for (auto& v : names)
            {
                auto candidate = v.get<std::string>();
                auto d         = Distance(word.substr(0, 128), candidate);
                if (d < score)
                {
                    score = d;
                    best  = candidate;
                }
            }
            return ". Did you mean " + best + "?";
        }
        J Check(const std::string& name, const J& args, OperationAccess level)
        {
            J names = J::array();
            for (auto& op : SceneOperations::Catalog())
            {
                names.push_back(op["name"]);
                if (op["name"] != name)
                    continue;
                Require(level != OperationAccess::Read || op["access"] == "read", "Editing disabled by --access read");
                Require(level >= OperationAccess::Run || op["access"] != "run", "Operation requires --access run");
                Require(level == OperationAccess::All || op["access"] != "all", "Running code requires --access all");
                Require(args.is_object(), "Expected object");
                auto& schema = op["schema"];
                const auto& required = schema.contains("anyOf") && !AssetDocuments::Handles(name, args) ?
                                           schema.at("anyOf").front().at("required") : schema.at("required");
                for (auto& key : required)
                    Require(args.contains(key.get<std::string>()), "Missing " + key.dump());
                for (auto& [key, v] : args.items())
                {
                    if (!schema["properties"].contains(key))
                    {
                        J keys = J::array();
                        for (auto& [k, x] : schema.at("properties").items())
                            keys.push_back(k);
                        if (name == "assets" && (key == "text" || key == "query"))
                            throw std::invalid_argument("Unknown argument " + key + " for assets. Did you mean name?");
                        throw std::invalid_argument("Unknown argument " + key + " for " + name + Suggest(key, keys));
                    }
                    auto type = schema["properties"][key].value("type", "");
                    Require(type.empty() || type == v.type_name() ||
                                (type == "integer" && v.is_number_integer() && v >= 0 &&
                                 v <= ((key == "offset" || key == "limit" || key == "since") ? 67108864u :
                                       (name == "export_run" && key == "frames")             ? UINT32_MAX :
                                                                                               65535u)),
                            key + " expects " + type);
                }
                return op;
            }
            throw std::invalid_argument("Unknown operation " + name + Suggest(name, names));
        }
    } // namespace SceneCommand

    const SceneOperations::Json& SceneOperations::Catalog()
    {
        static const J catalog = [] {
            J entries = J::parse(std::string(R"ops([
{"name":"timeline_tracks","description":"List script and fade tracks in an asset-relative .timeline file and optionally sample at seconds.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"seconds":{"type":"number"}},"required":["asset"],"additionalProperties":false}},
{"name":"timeline_script_set","description":"Set a script property track with Binding, Path, FieldType, optional InstanceID and Keys. To remove, supply remove with Binding, Path and optional InstanceID.","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"revision":{"type":"string"},"track":{"type":"object"},"remove":{"type":"object"}},"required":["asset","revision"],"additionalProperties":false}},
{"name":"timeline_fade_set","description":"Set the fade track with Color and Keys or pass remove=true.","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"revision":{"type":"string"},"track":{"type":"object"},"remove":{"type":"boolean"}},"required":["asset","revision"],"additionalProperties":false}},
{"name":"frame_stats","description":"Game update CPU and available viewport GPU statistics over recent game seconds, up to 1800 frames.","access":"read","schema":{"type":"object","properties":{"seconds":{"type":"number"}},"required":[],"additionalProperties":false}},
{"name":"log_read","description":"Read up to 200 log entries after since. Continue at position.","access":"read","schema":{"type":"object","properties":{"since":{"type":"integer"},"level":{"type":"string"},"source":{"type":"string"},"text":{"type":"string"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"capture","description":"Capture game camera as PNG with size WIDTHxHEIGHT, out path and up to eight times. Use picture to capture before enlargement. Set strictRayMaterials to reject ray tracing fallbacks. Set fileOnly to omit embedded PNG data. Editor panels use panel only.","access":"read","schema":{"type":"object","properties":{"panel":{"type":"string"},"fileOnly":{"type":"boolean"},"picture":{"type":"boolean"},"strictRayMaterials":{"type":"boolean"},"size":{"type":"string"},"out":{"type":"string"},"times":{"type":"array"}},"required":[],"additionalProperties":false}},
{"name":"ui_stack","description":"Push a screen by entity UUID or pop the top screen during Play.","access":"run","schema":{"type":"object","properties":{"action":{"type":"string","enum":["push","pop"]},"entity":{"type":"string"}},"required":["action"],"additionalProperties":false}},
{"name":"input","description":"Queue events at relative game seconds. Use key, button, pointer, wheel, padButton, axis or action with optional mapping file, value, at and hold.","access":"run","schema":{"type":"object","properties":{"events":{"type":"array"}},"required":["events"],"additionalProperties":false}},
{"name":"wait","description":"Step until a field compares true, exists changes, scene loads or seconds pass","access":"run","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"compare":{"type":"string"},"value":{},"exists":{"type":"boolean"},"scene":{"type":"string"},"log":{"type":"string"},"since":{"type":"integer"},"seconds":{"type":"number"},"timeout":{"type":"number"}},"required":[],"additionalProperties":false}},
{"name":"watch","description":"Sample 1 to 16 entity and path pairs every interval seconds","access":"run","schema":{"type":"object","properties":{"values":{"type":"array"},"seconds":{"type":"number"},"interval":{"type":"number"}},"required":["values","seconds"],"additionalProperties":false}},
)ops") + R"ops(
{"name":"strings_new","description":"Create a .kstrings table with entries keyed by text key then language.","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"locales":{"type":"array"},"defaultLocale":{"type":"string"},"entries":{"type":"object"}},"required":["name"],"additionalProperties":false}},
{"name":"strings_get","description":"Read a .kstrings table.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"}},"required":["file"],"additionalProperties":false}},
{"name":"strings_set","description":"Merge entries by key and language. A null translation removes that language, a null key value removes the key. Set replaceEntries to true to replace all entries.","access":"edit","schema":{"type":"object","properties":{"file":{"type":"string"},"locales":{"type":"array"},"defaultLocale":{"type":"string"},"entries":{"type":"object"},"replaceEntries":{"type":"boolean"}},"required":["file"],"additionalProperties":false}},
{"name":"strings_check","description":"Validate a .kstrings table.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"}},"required":["file"],"additionalProperties":false}},
{"name":"strings_missing","description":"List missing translations in a .kstrings table.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"}},"required":["file"],"additionalProperties":false}},
{"name":"ui_validate","description":"Check text keys and rich text in a .kui file and nested widgets.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"locale":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
{"name":"ui_animations","description":"List animations, keys and triggers in an asset-relative .kui file.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"file":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"ui_animation_sample","description":"Sample a named animation in seconds. Returns four lanes per keyed channel.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"file":{"type":"string"},"name":{"type":"string"},"seconds":{"type":"number"}},"required":["name","seconds"],"additionalProperties":false}},
{"name":"ui_animation_set","description":"Create or replace one animation using source fields Name, Length, FrameRate, Tracks. Or remove by name. Assign onOpen, onClose and states [{widgetID,state,animation}]. Empty names clear triggers.","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"file":{"type":"string"},"revision":{"type":"string"},"animation":{"type":"object"},"remove":{"type":"string"},"onOpen":{"type":"string"},"onClose":{"type":"string"},"states":{"type":"array"}},"required":[],"additionalProperties":false}},
)ops" + R"ops(
{"name":"ui_visual_get","description":"Read the five states, sources and material parameters of a widget by slash path in an asset-relative .kui file.","access":"read","schema":{"type":"object","properties":{"file":{"type":"string"},"widget":{"type":"string"}},"required":["file","widget"],"additionalProperties":false}},
{"name":"ui_visual_set","description":"Edit material, style, itemStyle, tooltipStyle or blurRadius. Null removes an override. Empty material disables it. Only material takes state Normal, Hovered, Pressed, Selected or Disabled.","access":"edit","schema":{"type":"object","properties":{"file":{"type":"string"},"widget":{"type":"string"},"state":{"type":"string"},"material":{},"style":{},"itemStyle":{},"tooltipStyle":{},"blurRadius":{}},"required":["file","widget"],"additionalProperties":false}},
{"name":"ui_new","description":"Create a .kui source file. Each widget needs name, type and center-relative rect [x,y,width,height] at 1920x1080. Types include Panel, Image, Text, UIInstance (ui asset ID), Button, Toggle, Slider, ScrollView, InputField, BackgroundBlur, ListView, Dropdown, ProgressBar and Tabs. Optional items, itemTemplate, itemCount, selectedIndex, rowHeight, tooltip, tooltipKey, tabTitle, tabKey, headerHeight, fillColor, direction, min, max, value, children, text, texture, material, style, itemStyle, tooltipStyle, states (each with material) and blurRadius. Use assets_import on the returned file then write UIScreenComponent.UI with the imported ID.","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"widgets":{"type":"array"}},"required":["name","widgets"],"additionalProperties":false}},
{"name":"script_new","description":"Create a script from the project template","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"test_run","description":"Run static [GameTest] Task methods in isolated Play sessions. Filter by name substring. Limit in frames.","access":"run","schema":{"type":"object","properties":{"filter":{"type":"string"},"limit":{"type":"integer"},"list":{"type":"boolean"},"exact":{"type":"boolean"}},"required":[],"additionalProperties":false}},
{"name":"script_build","description":"Compile and load project scripts","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_start","description":"Start a game session. Optional layout selects a bus asset for offline Play. Missing ui means no screen or focus and keyboard/mouse input.","access":"run","schema":{"type":"object","properties":{"layout":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"play_stop","description":"stop game session","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_pause","description":"Pause the game session. Missing ui means no screen or focus and keyboard/mouse input. Omitted errors and warning or error counts mean none.","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_resume","description":"resume game session","access":"run","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"play_step","description":"Advance 1 to 600 fixed frames and pause","access":"run","schema":{"type":"object","properties":{"frames":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"play_mix","description":"Mix the next 1 to 600 frames into a new project-relative WAV and pause. Report peak, RMS, integrated LUFS per bus and voice occlusion.","access":"run","schema":{"type":"object","properties":{"frames":{"type":"integer"},"out":{"type":"string"}},"required":["frames","out"],"additionalProperties":false}},
{"name":"play_state","description":"Report game session state. Missing ui means no screen or focus and keyboard/mouse input. Omitted errors and warning or error counts mean none.","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
)ops" + R"ops(
{"name":"search","description":"Find operations","access":"read","schema":{"type":"object","properties":{"query":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"describe","description":"Show one operation","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"new","description":"Start an empty scene","access":"edit","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"open","description":"Load or select a scene","access":"read","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"export_plan","description":"Build reached sources and list game content, sizes, warnings and errors","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"list","description":"List documents and unsaved state","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"close","description":"Close current scene","access":"read","schema":{"type":"object","properties":{"discard":{"type":"boolean"}},"required":[],"additionalProperties":false}},
{"name":"save","description":"Persist current scene","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"save_as","description":"Save to an unused path","access":"edit","schema":{"type":"object","properties":{"scene":{"type":"string"}},"required":["scene"],"additionalProperties":false}},
{"name":"revert","description":"Reload from disk","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"undo","description":"Undo last step","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"redo","description":"Redo last undone step","access":"edit","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"history","description":"List steps. Page undo and redo independently.","access":"read","schema":{"type":"object","properties":{"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"find","description":"Match entity or component names by substring, exact path, component and position bounds. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"},"path":{"type":"string"},"component":{"type":"string"},"lower":{"type":"array"},"upper":{"type":"array"},"tag":{"type":"string"},"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"read","description":"Read entity or scene fields. Page direct children.","access":"read","schema":{"type":"object","properties":{"component":{"type":"string"},"entity":{"type":"string"},"path":{"type":"string"},"depth":{"type":"integer"},"paths":{"type":"array","items":{"type":"string"}},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"components","description":"List addable components and creation presets","access":"read","schema":{"type":"object","properties":{},"required":[],"additionalProperties":false}},
{"name":"fields","description":"Describe component defaults, scene settings or a built script class","access":"read","schema":{"type":"object","properties":{"component":{"type":"string"},"kind":{"type":"string"},"script":{"type":"string"}},"required":[],"additionalProperties":false}},
{"name":"create","description":"Create empty entity or preset","access":"edit","schema":{"type":"object","properties":{"name":{"type":"string"},"kind":{"type":"string"},"parent":{"type":"string"}},"required":["name"],"additionalProperties":false}},
{"name":"delete","description":"Delete subtree","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"duplicate","description":"Duplicate subtree","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"move","description":"Reparent or reorder","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"parent":{"type":"string"},"before":{"type":"string"},"keepWorld":{"type":"boolean"}},"required":["entity"],"additionalProperties":false}},
{"name":"active","description":"Set active state","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"value":{"type":"boolean"}},"required":["entity","value"],"additionalProperties":false}},
{"name":"rename","description":"Change tag","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"name":{"type":"string"}},"required":["entity","name"],"additionalProperties":false}},
{"name":"attach_script","description":"Attach a built script class","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"class":{"type":"string"}},"required":["entity","class"],"additionalProperties":false}},
{"name":"add_sound","description":"Add a sound with an audio clip asset ID","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"clip":{"type":"string"}},"required":["entity","clip"],"additionalProperties":false}},
{"name":"add","description":"Add component","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"remove","description":"Remove component","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"reset","description":"Restore component defaults","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"component":{"type":"string"}},"required":["entity","component"],"additionalProperties":false}},
{"name":"write","description":"Set dotted field or indexed element","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"value":{}},"required":["path","value"],"additionalProperties":false}},
{"name":"insert","description":"Insert list element or map entry","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{},"value":{}},"required":["path","index","value"],"additionalProperties":false}},
{"name":"erase","description":"Erase list element or map entry","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{}},"required":["path","index"],"additionalProperties":false}},
{"name":"reorder","description":"Move list element","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"index":{},"to":{"type":"integer"}},"required":["path","index","to"],"additionalProperties":false}},
{"name":"batch","description":"Atomic edits with optional as alias referenced as $alias","access":"edit","schema":{"type":"object","properties":{"steps":{"type":"array"},"summary":{"type":"boolean"}},"required":["steps"],"additionalProperties":false}},
{"name":"place","description":"Instantiate prefab by asset id or unambiguous source name","access":"edit","schema":{"type":"object","properties":{"asset":{"type":"string"},"parent":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
)ops" + R"ops(
{"name":"prefab_create","description":"Save an object as a new .prefab and link it in place","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"nested":{"type":"boolean"},"replace":{"type":"boolean"}},"required":["entity","path"],"additionalProperties":false}},
{"name":"prefab_unpack","description":"Keep the objects and remove the prefab link","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"complete":{"type":"boolean"}},"required":["entity"],"additionalProperties":false}},
{"name":"prefab_apply","description":"Save instance changes to the prefab. Choose a field path, scope object or scope all.","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"field":{"type":"string"},"scope":{"type":"string"},"key":{"type":"string"},"target":{"type":"string"},"addition":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"prefab_revert","description":"Discard instance changes. Choose a field path, scope object or scope all.","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"path":{"type":"string"},"field":{"type":"string"},"scope":{"type":"string"},"key":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"overrides","description":"List prefab overrides","access":"read","schema":{"type":"object","properties":{"entity":{"type":"string"}},"required":["entity"],"additionalProperties":false}},
{"name":"revert_override","description":"Revert a prefab node","access":"edit","schema":{"type":"object","properties":{"entity":{"type":"string"},"key":{"type":"string"},"field":{"type":"string"}},"required":["entity","key"],"additionalProperties":false}},
{"name":"asset","description":"Resolve a unique product by ID, path or name. A write or insert can use a value object containing only asset for this lookup.","access":"read","schema":{"type":"object","properties":{"type":{"type":"string"},"asset":{"type":"string"}},"required":["asset"],"additionalProperties":false}},
{"name":"assets","description":"Search project products by name and type. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"name":{"type":"string"},"type":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}},
{"name":"uses","description":"Find product references in open documents and saved project scenes. Page with offset and limit.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["asset"],"additionalProperties":false}},
{"name":"text","description":"Read UTF-8 source asset. Page by Unicode character.","access":"read","schema":{"type":"object","properties":{"asset":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":["asset"],"additionalProperties":false}}
])ops");
            AssetDocuments::ExtendCatalog(entries);
#ifdef _WIN32
            for (const auto name : {"export", "export_run"})
            {
                auto schema = J::parse(
                    R"({"type":"object","properties":{"out":{"type":"string"},"configuration":{"type":"string","enum":["Development","Release"]},"scripts":{"type":"string","enum":["CoreCLR","NativeAot"]},"name":{"type":"string"},"startup":{"type":"string"},"version":{"type":"string"},"icon":{"type":"string"},"no-encryption":{"type":"boolean"}},"required":["out"],"additionalProperties":false})");
                bool launch = std::string_view(name) == "export_run";
                if (launch)
                {
                    schema["properties"]["frames"] = {{"type", "integer"},
                                                      {"description", "Run offscreen for this many frames."}};
                    schema["properties"]["status"] = {
                        {"type", "string"},
                        {"description", "Check the first frame of this build ID without exporting again."}};
                }
                entries.push_back(
                    {{"name", name},
                     {"description",
                      launch ? "Export and launch the new game. Pass out and status to check its first frame." :
                               "Export a Windows game from saved files."},
                     {"access", "all"},
                     {"schema", schema}});
            }
#endif
            entries.push_back(J::parse(
                R"({"name":"cs_run","description":"Run a C# method body with AgentContext context. Return a value. Timeout ends the request but cannot stop code.","access":"all","schema":{"type":"object","properties":{"code":{"type":"string"},"timeoutMs":{"type":"integer","minimum":1,"default":10000}},"required":["code"],"additionalProperties":false}})"));
            entries.push_back(J::parse(
                R"({"name":"guide","description":"Find topics and examples. Omit topic to list all.","access":"read","schema":{"type":"object","properties":{"topic":{"type":"string"},"query":{"type":"string"},"offset":{"type":"integer"},"limit":{"type":"integer"}},"required":[],"additionalProperties":false}})"));
            return entries;
        }();
        return catalog;
    }
#ifdef _WIN32
    ExportRequest SceneOperations::ExportOptions(const fs::path&    file,
                                                 const std::string& operation,
                                                 const Json&        args,
                                                 OperationAccess    access)
    {
        Check(operation, args, access);
        for (const auto& [key, value] : args.items())
        {
            if (value.is_string() &&
                (value == "" || value.get_ref<const std::string&>().find('\0') != std::string::npos))
                throw std::invalid_argument("Invalid " + key);
        }
        ExportRequest request;
        request.File    = file;
        request.Output  = fs::u8path(args.at("out").get<std::string>());
        request.Launch  = operation == "export_run";
        request.Options = args;
        if (args.contains("frames") && args.at("frames") == 0)
            throw std::invalid_argument("Choose a positive frame count");
        if (args.contains("status") && args.size() != 2)
            throw std::invalid_argument("Use only out and status to check a launch");
        if (args.contains("configuration"))
        {
            const auto& value = args.at("configuration");
            if (value != "Development" && value != "Release")
                throw std::invalid_argument("Choose Development or Release");
            request.Development = value == "Development";
        }
        if (args.contains("scripts"))
        {
            const auto& value = args.at("scripts");
            if (value != "CoreCLR" && value != "NativeAot")
                throw std::invalid_argument("Choose CoreCLR or NativeAot");
            request.Scripts = value == "CoreCLR" ? ScriptBackend::CoreCLR : ScriptBackend::NativeAot;
        }
        request.Player = ExportService::PlayerProgram();
        return request;
    }
    void SceneOperations::PrepareExportScripts()
    {
        if (!ScriptEngine::IsInitialized() && fs::is_regular_file(Root / "Scripts/GameScripts.csproj"))
        {
            OwnScripts = ScriptEngine::Init(ScriptInitOptions::Editor());
            Require(OwnScripts, "Cannot start script inspection: " + ScriptEngine::GetLastError());
        }
    }
    ExportEditorState SceneOperations::ExportState() const
    {
        bool dirty = AssetEdits.HasUnsavedChanges();
        for (const auto& entry : Documents)
            dirty |= entry.second.Dirty();
        return {Play.IsActive(), false, false, dirty};
    }
#endif

    void AssetDocuments::CheckArguments(const std::string& op, const Json& args)
    {
        Check(op, args, OperationAccess::Edit);
    }

    SceneOperations::SceneOperations(fs::path root, OperationAccess level) : Root(fs::canonical(root)), Level(level) {}
    SceneOperations::~SceneOperations()
    {
        if (Play.IsActive())
            Play.Stop(*Documents.at(Selected).Current);
        if (OwnScripts)
            ScriptEngine::ShutDown();
    }

    J SceneOperations::NewScript(const fs::path& project, const J& args)
    {
        Check("script_new", args, OperationAccess::Edit);
        const auto name = args.at("name").get<std::string>();
        ScriptTools::Names names;
        if (fs::exists(project))
            for (const auto& entry : ScriptTools::Sources(project))
                names.push_back(entry.Name);
        std::string qualified;
        auto error = ScriptTools::Create(project, KansFileSystem::GetScriptAssemblyPath().parent_path(),
                                         {}, project.parent_path(), name, names, qualified);
        Require(error.empty(), error);
        return {{"project", project.generic_u8string()}, {"class", qualified},
                {"file", (project.parent_path() / fs::u8path(name + ".cs")).generic_u8string()}};
    }

    static J SceneUses(const fs::path&                      root,
                       const fs::path&                      assets,
                       const std::map<std::string, Scene*>& open,
                       const J&                             args,
                       const std::function<J()>&            assetRows,
                       AssetManager*                        manager)
    {
        Check("uses", args, OperationAccess::Read);
        auto id = args.at("asset").get<std::string>();
        if (!AssetID::FromString(id).IsValid())
        {
            Require(bool(assetRows), "Project asset source unavailable");
            id = MatchAssets(assetRows(), "asset", {{"asset", id}}).at(0).at("id").get<std::string>();
        }
        Require(AssetID::FromString(id).IsValid(), "Expected imported product id");
        J    usages = J::array(), errors = J::array();
        const auto              wanted = AssetID::FromString(id);
        std::map<AssetID, bool> inherited;
        auto collect = [&](const std::string& scenePath, Scene& scene) {
            auto found = Execute(scene, "uses", {{"asset", id}});
            for (auto& path : found.at("references"))
                usages.push_back({{"scene", scenePath}, {"path", path}});
            if (!manager)
                return;
            auto registry = manager->GetRegistry();
            WalkEntities(scene, [&](Entity item, const std::string&) {
                if (!item.HasComponent<PrefabInstanceComponent>() || item.HasComponent<PrefabOwnedComponent>())
                    return;
                const auto asset = item.GetComponent<PrefabInstanceComponent>().Prefab;
                if (!inherited.count(asset))
                {
                    std::set<AssetID>    seen;
                    std::vector<AssetID> pending {asset};
                    while (!pending.empty())
                    {
                        const auto next = pending.back();
                        pending.pop_back();
                        if (!seen.insert(next).second)
                            continue;
                        if (auto record = registry->Find(next, manager->GetTarget()))
                            for (auto dependency : record->Metadata.Dependencies)
                                pending.push_back(dependency);
                    }
                    inherited[asset] = asset != wanted && seen.count(wanted);
                }
                if (inherited.at(asset))
                    usages.push_back({{"scene", scenePath}, {"path", Id(item) + ".From prefab " + asset.ToString()}});
            });
        };
        for (auto& [scenePath, document] : open)
            collect(scenePath, *document);
        if (!assets.empty() && fs::exists(assets))
            for (const auto& entry : fs::recursive_directory_iterator(assets))
            {
                if (entry.path().extension() != ".kans" || !entry.is_regular_file())
                    continue;
                auto file     = fs::canonical(entry.path());
                auto relative = file.lexically_relative(root);
                if (relative.empty() || *relative.begin() == "..")
                    continue;
                auto key = relative.generic_u8string();
                if (open.count(key))
                    continue;
                auto result = SceneSerializer::DeserializeChecked(file);
                if (auto failure = std::get_if<AssetError>(&result))
                    errors.push_back({{"scene", key}, {"error", failure->Message}});
                else
                {
                    auto& loaded = *std::get<Ref<Scene>>(result);
                    collect(key, loaded);
                }
            }
        std::stable_sort(usages.begin(), usages.end(), [](const J& left, const J& right) {
            return left.at("scene") < right.at("scene");
        });
        auto page      = Page(args, "references", std::move(usages));
        page["errors"] = errors;
        return page;
    }

    J SceneOperations::Uses(const fs::path&                      root,
                            const fs::path&                      assets,
                            const std::map<std::string, Scene*>& open,
                            const J&                             args,
                            const std::function<J()>&            assetRows)
    {
        return SceneUses(root, assets, open, args, assetRows, open.empty() ? nullptr : open.begin()->second->GetAssetManager());
    }

    J SceneOperations::Discover(const J& catalog, const std::string& name, const J& args, bool fullAccess)
    {
        J    result = {{"operations", J::array()}};
        auto query  = args.value("query", "");
        auto visit  = [&](const J& entries) -> J {
            for (const auto& entry : entries)
            {
                if (entry.at("access") == "all" && !fullAccess)
                    continue;
                if (name == "describe")
                {
                    if (entry.at("name") == args.at("name"))
                        return entry;
                }
                else if (entry.at("name").get_ref<const std::string&>().find(query) != std::string::npos ||
                         entry.at("description").get_ref<const std::string&>().find(query) != std::string::npos)
                    result["operations"].push_back({{"name", entry.at("name")},
                                                    {"description", entry.at("description")},
                                                    {"access", entry.at("access")}});
            }
            return nullptr;
        };
        auto found = visit(catalog);
        if (!found.is_null())
            return found;
        if (fullAccess && ScriptEngine::IsInitialized())
        {
            auto reply = ScriptEngine::AgentCommand("{}");
            if (!reply.empty())
            {
                auto project = J::parse(reply);
                found        = visit(project.at("operations"));
                if (!found.is_null())
                    return found;
                if (!project.at("errors").empty())
                    result["errors"] = project.at("errors");
            }
        }
        Require(name == "search", "Unknown operation. Call search");
        return result;
    }

    J SceneOperations::Call(const std::string& name, const J& args)
    {
        const bool code = name.rfind("project.", 0) == 0 || name == "cs_run";
        if (name == "guide")
            return Guide(Catalog(), args, Level == OperationAccess::All);
        if (code)
            Require(Level == OperationAccess::All, "Running code requires --access all");
        else
            Check(name, args, Level);
        if (AssetDocuments::Handles(name, args) || IsUIFile(name))
        {
            AssetEdits.Moved = [this](const fs::path& from, const fs::path& to) {
                for (auto it = Documents.begin(); it != Documents.end(); ++it)
                    if (it->second.File == from)
                    {
                        auto node          = Documents.extract(it);
                        node.mapped().File = to;
                        if (Selected == node.key())
                            Selected = to.lexically_relative(Root).generic_u8string();
                        node.key() = to.lexically_relative(Root).generic_u8string();
                        Documents.insert(std::move(node));
                        break;
                    }
            };
            AssetEdits.StageScene = [this](std::vector<SourceChange>& files) {
                auto& doc = Documents.at(Selected);
                Require(fs::weakly_canonical(doc.File) == doc.File, "Scene path changed");
                files.push_back({doc.File,
                                 doc.New ? std::nullopt : std::optional<std::string>(doc.Baseline),
                                 Checked(SceneSerializer(doc.Current).EncodeChecked())});
            };
            AssetEdits.SceneBatch =
                [this](const J& batch, const std::function<J()>& rows, const std::function<void()>& publish) {
                    auto& doc   = Documents.at(Selected);
                    auto  result = ApplyAt(
                        Root, *doc.Current, doc.History, "batch", batch, Level, false, rows, publish, &AssetEdits);
                    if (batch.at("save") == true)
                    {
                        doc.Baseline = Contents(doc.File);
                        doc.New      = false;
                        doc.History.MarkSaved();
                    }
                    return result;
                };
            AssetEdits.Rows = AssetRows;
            AssetEdits.Assets = GameAssets;
            if (IsUIFile(name))
            {
                Require(!Play.IsActive() || Check(name, args, Level).at("access") == "read",
                        "Stop Play before editing UI");
                return UIFile(AssetDirectory, name, args, GameAssets ? GameAssets() : nullptr, {}, &AssetEdits);
            }
            return AssetEdits.Call(AssetDirectory, Documents.count(Selected) ? Documents.at(Selected).Current.get() : nullptr,
                                   name, args, Play.IsActive());
        }
        auto       project     = Root / "Scripts/GameScripts.csproj";
        const auto assembly    = project.parent_path() / "bin/Debug/net10.0/GameScripts.dll";
        auto       loadScripts = [&]() {
            if (!ScriptEngine::IsInitialized())
                OwnScripts = ScriptEngine::Init(ScriptInitOptions::Editor());
            ScriptTools::Index sources;
            auto error = ScriptEngine::IsInitialized() ? ScriptTools::LoadProject(project, assembly, false, sources) :
                                                               ScriptEngine::GetLastError();
            BuildFailed = !ScriptEngine::IsInitialized() || !error.empty();
            return error;
        };
        if (name == "describe" && Play.IsActive() && args.value("name", "").rfind("project.", 0) == 0)
            throw std::invalid_argument("Stop Play before inspecting project tools");
        if (name == "export_plan")
        {
            Require(!Play.IsActive(), "Stop Play before planning an export");
            Require(AssetEdits.Imports, "Open a project first");
            for (const auto& [key, doc] : Documents)
                Require(!doc.Dirty(), "Save or discard changes to " + key + " first");
            Require(!AssetEdits.HasUnsavedChanges(), "Save or discard asset changes first");
            if (!ScriptEngine::IsInitialized() && fs::is_regular_file(assembly) && Level == OperationAccess::All)
            {
                auto error = loadScripts();
                Require(!BuildFailed, error);
            }
            auto file = FindProjectFile(Root);
            if (auto error = std::get_if<AssetError>(&file))
                throw std::runtime_error(error->Message);
            return AssetEdits.Imports->ExportPlanReport(std::get<fs::path>(file));
        }
        if (code)
        {
            if (!ScriptEngine::IsInitialized() && name == "cs_run" && !fs::is_regular_file(assembly))
            {
                OwnScripts = ScriptEngine::Init(ScriptInitOptions::Editor());
                Require(OwnScripts, ScriptEngine::GetLastError());
            }
            if (!ScriptEngine::IsInitialized() && fs::is_regular_file(assembly))
            {
                auto error = loadScripts();
                Require(!BuildFailed, error);
            }
            AssetEdits.Rows   = AssetRows;
            AssetEdits.Assets = GameAssets;
            auto* doc         = Documents.count(Selected) ? &Documents.at(Selected) : nullptr;
            return AssetEdits.RunCode(AssetDirectory,
                                      doc ? doc->Current.get() : nullptr,
                                      doc ? &doc->History : nullptr,
                                      name,
                                      args,
                                      Level == OperationAccess::All,
                                      Play.IsActive());
        }
        auto needsScripts = [](const std::string& op, const J& input) {
            return op == "attach_script" || (op == "fields" && input.contains("script")) ||
                   input.value("path", "").rfind("ScriptComponent.Entries", 0) == 0 ||
                   (input.contains("paths") &&
                    std::any_of(input.at("paths").begin(), input.at("paths").end(), [](const J& path) {
                        return path.is_string() && path.get<std::string>().rfind("ScriptComponent.Entries", 0) == 0;
                    }));
        };
        if (!ScriptEngine::IsInitialized() && !BuildFailed && fs::is_regular_file(project) &&
            (needsScripts(name, args) ||
             (name == "batch" && std::any_of(args.at("steps").begin(), args.at("steps").end(), [&](const J& step) {
                  return needsScripts(step.value("op", ""), step);
              }))))
        {
            if (Level >= OperationAccess::Run)
            {
                auto report = Call("script_build", J::object());
                Require(report.at("reloaded") == true, "Cannot load script fields. " + report.dump().substr(0, 2048));
            }
            else if (fs::is_regular_file(assembly))
            {
                // Read and edit clients may inspect an existing assembly but cannot build or run it.
                auto error = loadScripts();
                Require(!BuildFailed, error);
            }
        }
        if (name == "frame_stats")
            return Stats(Play, args);
        if (name == "log_read")
            return LogRead(args);
        if (name == "script_new")
        {
            Require(!Play.IsActive(), "Stop Play before creating a script");
            auto result = NewScript(project, args);
            BuildFailed = true;
            return result;
        }
        if (name == "test_run")
        {
            Require(!Play.IsActive() && Documents.count(Selected), "Open a scene and stop Play before running tests");
            if (!ScriptEngine::IsInitialized())
                Call("script_build", J::object());
            Require(!BuildFailed, "Build scripts successfully before running tests");
            auto& document = Documents.at(Selected);
            if (GameAssets)
                document.Current->SetPrefabAssetManager(GameAssets());
            return RunTests(*document.Current, Root, document.File, args);
        }
        if (name == "script_build")
        {
            Require(!Play.IsActive(), "Stop Play before building scripts");
            Require(fs::is_regular_file(project), "No script project. Call script_new first");
            BuildFailed = true;
            ScriptBuild::Cancellation cancellation;
            auto core = KansFileSystem::GetScriptAssemblyPath().parent_path();
            auto task = std::async(std::launch::async, [&] {
                return ScriptBuild::Build(project, ScriptBuild::Config::Debug, core, {}, &cancellation);
            });
            if (task.wait_for(std::chrono::seconds(180)) != std::future_status::ready)
            {
                cancellation.Cancel();
                throw std::runtime_error("Script build timed out after 180 seconds");
            }
            auto build = task.get();
            std::string error;
            if (build.Success)
                error = loadScripts();
            return WithLog(BuildReport(build, !BuildFailed, error, Documents.count(Selected) ? Documents.at(Selected).Current.get() : nullptr), LogPosition);
        }
        if (name == "ui_stack")
            return UIStack(Play, args);
        if (name == "input")
            return Input(Play, args, Lifetime);
        if (name == "watch" || name == "wait")
        {
            Require(Play.IsActive(), "Play stopped. Call play_start first");
            return Observe(Play, *Documents.at(Selected).Current, Selected, name, args);
        }
        if (name == "play_state")
            return WithLog(PlayState(Play, Selected), LogPosition);
        if (name.rfind("play_", 0) == 0)
        {
            Require(Documents.count(Selected), "Open a scene first");
            auto& scene = *Documents.at(Selected).Current;
            if (name == "play_start")
            {
                Require(!Play.IsActive(), "Play already active");
                if (!OwnScripts && !ScriptEngine::IsInitialized() && !BuildFailed && fs::is_regular_file(project))
                {
                    auto report = Call("script_build", J::object());
                    Require(report.at("reloaded") == true,
                            "Play blocked by script build. " + report.dump().substr(0, 2048));
                }
                Require(!BuildFailed, "Build scripts successfully with script_build before Play");
                Require(bool(scene.GetCameraEntity()), "No primary camera. Set CameraComponent.Primary before Play");
                if (GameAssets)
                    scene.SetPrefabAssetManager(GameAssets());
                Play.SetProjectRoot(Root);
                Play.SetInitialScene(Documents.at(Selected).File);
                Play.FeedUIInput({}, {{0, 0}, {1920, 1080}});
                Audio = std::make_unique<AudioEngine>();
                AudioEngineConfig config;
                config.Mode = AudioOutputMode::Offline;
                if (auto error = Audio->Init(config))
                    throw std::runtime_error(*error);
                auto layout = AssetEdits.Imports ? AssetEdits.Imports->GetConfig().AudioBusLayout : AssetID {};
                if (args.contains("layout"))
                {
                    Require(bool(AssetRows), "Open the project to select a bus layout");
                    auto match =
                        MatchAssets(AssetRows(), "read", {{"asset", args.at("layout")}, {"type", "AudioBusLayout"}});
                    layout = AssetID::FromString(match[0].at("id").get<std::string>());
                }
                if (layout.IsValid())
                {
                    Require(bool(GameAssets), "Open the project to load the bus layout");
                    auto loaded = GameAssets()->Load<AudioBusLayoutAsset>(layout);
                    if (auto* error = std::get_if<AssetError>(&loaded))
                        throw std::invalid_argument(error->Message);
                    if (auto error = Audio->ApplyBusLayout(std::get<0>(loaded)->GetData()))
                        throw std::invalid_argument(*error);
                }
                scene.SetAudioEngine(Audio.get());
                try
                {
                    Play.Play(scene);
                    if (Play.IsActive())
                        Play.Update(scene, ScenePlaySession::FixedStep);
                    Require(Play.IsActive() && Play.GetFrameCount(), "Play failed. " + Play.GetLastUpdateError());
                    MixStep(Play, scene);
                }
                catch (...)
                {
                    if (Play.IsActive())
                        Play.Stop(scene);
                    scene.SetAudioEngine(nullptr);
                    Audio.reset();
                    throw;
                }
            }
            else
            {
                Require(Play.IsActive(), "Play stopped. Call play_start first");
                if (name == "play_mix")
                    return WithLog(MixRange(Play, scene, Root, args), LogPosition);
                if (name == "play_stop")
                {
                    Play.Stop(scene);
                    scene.SetAudioEngine(nullptr);
                    Audio.reset();
                }
                else if (name == "play_pause")
                    Play.Pause();
                else if (name == "play_resume")
                    Play.Play(scene);
                else
                    Advance(Play, scene, args.value("frames", 1));
            }
            return WithLog(PlayState(Play, Selected), LogPosition);
        }
        if (Play.IsActive() && name != "search" && name != "describe" && name != "list" && name != "uses")
        {
            Require(name == "read" || name == "write" || name == "find" || name == "fields",
                    "Stop Play before " + name);
            Require(args.value("path", "").rfind("Project.", 0) != 0, "Stop Play before accessing project settings");
            SceneHistory transient;
            auto         result =
                ApplyAt(Root, *Documents.at(Selected).Current, transient, name, args, Level, false, AssetRows);
            if (name == "write")
                result["saved"] = false;
            return result;
        }
        if (name == "search" || name == "describe")
        {
            if (Level == OperationAccess::All && !ScriptEngine::IsInitialized() && fs::is_regular_file(assembly))
            {
                auto error = loadScripts();
                if (BuildFailed)
                {
                    if (name == "describe" && args.at("name").get<std::string>().rfind("project.", 0) == 0)
                        throw std::runtime_error(error);
                    auto result = Discover(Catalog(), name, args, true);
                    if (name == "search")
                        result["errors"] = J::array({error});
                    return result;
                }
            }
            return Discover(Catalog(), name, args, Level == OperationAccess::All);
        }
        if (name == "find" && args.contains("asset"))
        {
            auto query     = args;
            query["asset"] = Call("asset", {{"asset", args.at("asset")}}).at("id");
            Require(Documents.count(Selected) != 0, "Open a scene first");
            return Apply(Documents.at(Selected), name, query, Level);
        }
        if (name == "uses")
        {
            std::map<std::string, Scene*> open;
            for (auto& [key, document] : Documents)
                open.emplace(key, document.Current.get());
            return SceneUses(Root, AssetDirectory, open, args, AssetRows, GameAssets ? GameAssets() : nullptr);
        }
        if (name == "asset" || name == "assets" || name == "text" || name == "place")
        {
            if (name == "place" && GameAssets && Documents.count(Selected))
                Documents.at(Selected).Current->SetPrefabAssetManager(GameAssets());
            auto id = args.value("asset", "");
            if (name == "place" && !AssetRows && AssetID::FromString(id).IsValid())
            {
                Require(Documents.count(Selected) != 0, "Open a scene first");
                return Apply(Documents.at(Selected), name, args, Level);
            }
            Require(bool(AssetRows), "Project asset source unavailable");
            auto matches = MatchAssets(AssetRows(), name, args);
            if (name == "assets")
            {
                auto order = [](const J& item) {
                    const auto& type = item.at("type");
                    return std::make_pair(item.at("source_path").get<std::string>(),
                                          type == "Model" ? 0 : type == "StaticMesh" ? 1 : 2);
                };
                std::stable_sort(matches.begin(), matches.end(),
                                 [&](const J& a, const J& b) { return order(a) < order(b); });
                J paging = args;
                if (!paging.contains("limit"))
                    paging["limit"] = 16;
                auto result = Page(paging, "assets", std::move(matches));
                result["remaining"] = result.at("count").get<size_t>() - result.at("offset").get<size_t>() -
                                      result.at("assets").size();
                return result;
            }
            if (name == "asset")
                return matches.at(0);
            if (name == "text")
            {
                auto file = fs::canonical(AssetDirectory / fs::u8path(matches[0].at("source_path").get<std::string>()));
                auto relative = file.lexically_relative(Root);
                Require(!relative.empty() && *relative.begin() != ".." && fs::is_regular_file(file),
                        "Source outside project");
                auto bytes = Contents(file);
                Require(bytes.find('\0') == std::string::npos, "Expected UTF-8 text");
                size_t first = args.value("offset", size_t(0)), limit = args.value("limit", bytes.size()), count = 0,
                       start = bytes.size(), end = bytes.size();
                for (size_t i = 0; i < bytes.size(); ++i)
                    if ((bytes[i] & 0xc0) != 0x80)
                    {
                        if (count == first)
                            start = i;
                        if (count == first + limit)
                            end = i;
                        ++count;
                    }
                J result = {{"text", bytes.substr(start, end - start)},
                            {"count", count},
                            {"offset", first},
                            {"more", end < bytes.size()}};
                result.dump();
                return result;
            }
            auto resolved     = args;
            resolved["asset"] = matches[0].at("id");
            Require(Documents.count(Selected) != 0, "Open a scene first");
            return Apply(Documents.at(Selected), name, resolved, Level);
        }
        if (name == "fields" && args.contains("script"))
            return ScriptFields(Root, args);
        if (name == "components" || name == "fields")
        {
            auto scene = CreateRef<Scene>();
            return Execute(*scene, name, args);
        }
        auto status = [&]() {
            J rows = J::array();
            for (auto& [key, d] : Documents)
                rows.push_back({{"scene", key}, {"dirty", d.Dirty()}});
            return J {{"selected", Selected}, {"documents", rows}};
        };
        if (name == "list")
            return status();
        fs::path    file;
        std::string key;
        if (args.contains("scene"))
        {
            auto relative = fs::u8path(args.at("scene").get<std::string>());
            Require(relative.generic_u8string().find('\0') == std::string::npos && !relative.has_root_path() &&
                        relative.extension() == ".kans" && relative.generic_u8string().find(':') == std::string::npos,
                    "Expected relative .kans path");
            file       = fs::weakly_canonical(Root / relative);
            auto local = file.lexically_relative(Root);
            Require(!local.empty() && *local.begin() != ".." && file.extension() == ".kans", "Scene outside project");
            key = local.generic_u8string();
        }
        if (name == "open" || name == "new")
        {
            if (!Documents.count(key))
            {
                SceneDocument d;
                d.File = file;
                d.New  = name == "new";
                if (d.New)
                {
                    Require(!fs::exists(file), "Scene exists");
                    d.Current = CreateRef<Scene>(file.stem().u8string());
                    d.Current->SetEnvironmentSettings(EnvironmentSettings {});
                }
                else
                {
                    d.Baseline = Contents(file);
                    d.Current  = Checked(SceneSerializer::DeserializeChecked(file));
                    Require(Contents(file) == d.Baseline, "Scene changed during open");
                }

                if (GameAssets)
                    BindScenePrefabs(*d.Current, GameAssets());
                Documents.emplace(key, std::move(d));
            }
            else
                Require(name == "open", "Scene already open");
            Selected    = key;
            auto answer = status();
            if (name == "open")
            {
                auto&       scene = *Documents.at(key).Current;
                const auto& map   = scene.GetEnvironmentSettings().Map;
                if (!map.empty() && !fs::is_regular_file(Root / map))
                    answer["warnings"].push_back("Environment.Map does not exist: " + (Root / map).generic_u8string());
                if (AssetRows)
                {
                    auto ids = scene.GetReferencedAssets();
                    if (!ids.empty())
                    {
                        std::set<std::string>              products;
                        std::map<std::string, std::string> sources;
                        for (const auto& row : AssetRows())
                        {
                            sources[row.at("source_id").get<std::string>()] = row.at("source_path").get<std::string>();
                            products.insert(row.at("id").get<std::string>());
                        }
                        std::set<std::string> missing;
                        for (auto id : ids)
                        {
                            auto source = sources.find(id.GetSourceID().ToString());
                            if (source != sources.end() && !products.count(id.ToString()))
                                missing.insert(source->second);
                        }
                        if (!missing.empty())
                        {
                            J paths = J::array();
                            for (const auto& path : missing)
                                if (paths.size() < 8)
                                    paths.push_back(path);
                            answer["missingAssets"] = {{"count", missing.size()}, {"paths", paths},
                                                       {"hint", "Run assets_import for the missing sources"}};
                        }
                    }
                }
            }
            return answer;
        }
        Require(Documents.count(Selected) != 0, "Open a scene first");
        auto& d = Documents.at(Selected);
        if (ProjectPath(name, args))
            return ApplyAt(Root, *d.Current, d.History, name, args, Level);
        if (name == "close")
        {
            Require(args.value("discard", false) || (!d.Dirty()), "Unsaved changes. Save or specify discard");
            Documents.erase(Selected);
            Selected = Documents.empty() ? "" : Documents.begin()->first;
            return status();
        }
        if (name == "revert")
        {
            Require(fs::weakly_canonical(d.File) == d.File, "Scene path changed");
            auto bytes  = Contents(d.File);
            auto loaded = Checked(SceneSerializer::DeserializeChecked(d.File));
            Require(bytes == Contents(d.File), "Scene changed during revert");
            if (GameAssets)
                BindScenePrefabs(*loaded, GameAssets());
            d.Current = loaded;
            d.ClearHistory();
            d.New      = false;
            d.Baseline = std::move(bytes);
            return status();
        }
        if (name == "save" || name == "save_as")
        {
            if (name == "save")
            {
                file = d.File;
                key  = Selected;
            }
            else
                Require(!Documents.count(key), "Scene already open");
            Require(fs::weakly_canonical(file) == file, "Scene path changed");
            Require((name == "save_as" || d.New) ? !fs::exists(file) :
                                                   (fs::exists(file) && Contents(file) == d.Baseline),
                    "Scene changed on disk or destination exists");
            auto result = SceneSerializer(d.Current).SerializeChecked(file);
            if (auto error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            d.File     = file;
            d.Baseline = Contents(file);
            d.New      = false;
            d.History.MarkSaved();
            if (key != Selected)
            {
                auto item  = Documents.extract(Selected);
                item.key() = key;
                Documents.insert(std::move(item));
                Selected = key;
            }
            return status();
        }
        if (name == "write" || name == "insert" || name == "batch" || name == "prefab_create" ||
            name == "prefab_apply" || name == "prefab_revert")
        {
            AssetEdits.Assets = GameAssets;
            if (GameAssets)
                d.Current->SetPrefabAssetManager(GameAssets());
            return ApplyAt(Root, *d.Current, d.History, name, args, Level, false, AssetRows, {}, &AssetEdits);
        }
        return Apply(d, name, args, Level);
    }
} // namespace Kans
