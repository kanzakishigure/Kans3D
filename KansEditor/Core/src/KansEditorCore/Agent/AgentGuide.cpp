#include <algorithm>
#include <stdexcept>
#include "KansEditorCore/Scene/SceneOperations.h"

namespace Kans
{
    SceneOperations::Json SceneOperations::Guide(const Json& catalog, const Json& args, bool fullAccess)
    {
        AssetDocuments::CheckArguments("guide", args);
        using J = Json;
        struct Topic
        {
            const char* Name;
            const char* Text;
            const char* Operation;
            J           Values;
        };
        const Topic topics[] = {
            {"finding",
             "Search by a word, then describe the operation by name. Call it with name and args.",
             "search",
             {{"query", "create"}}},
            {"identifiers",
             "Use find to get a decimal entity ID. Paths and names work when unique. Product IDs have two hexadecimal "
             "parts separated by a colon.",
             "find",
             {{"name", "Lamp"}}},
            {"steps",
             "One edit is one undo step. Batch related changes together. Give a creation an alias with as and use "
             "$alias later in the same batch.",
             "batch",
             {{"steps",
               J::array({{{"op", "create"}, {"name", "Lamp"}, {"as", "lamp"}},
                         {{"op", "add"}, {"entity", "$lamp"}, {"component", "PointLightComponent"}}})}}},
            {"scenes",
             "Open a project-relative .kans scene. Use components and fields to inspect the choices. Stop Play before "
             "saving the edited scene.",
             "create",
             {{"name", "Lamp"}, {"kind", "PointLightComponent"}}},
            {"assets",
             "Use asset-folder paths. Describe a kind, read the draft, then send its revision with write and save. "
             "Import external files with assets_import.",
             "describe",
             {{"kind", "material"}}},
            {"runtime_assets",
             "Make a picture and sprite in Awake. Hold them until OnDestroy. Move the object to draw a trail. "
             "Use a material instance for shared changes and SetMaterialParameter for one object. "
             R"(private RuntimeTexture? image;
private RuntimeSprite? icon;
protected override void Awake()
{
    image = RuntimeTexture.Create("Score", 1, 1);
    image.SetPixels(0, 0, 1, 1, new byte[] { 255, 0, 0, 255 });
    icon = image.Sprite("Digit", 0, 0, 1, 1, 1);
    Entity.AddComponent<SpriteRenderer>().Sprite = icon;
    var line = Entity.AddComponent<Line>();
    line.SetPoint(1, new Vector3(3, 2, 0));
    line.SetWidthKeys(new Vector2[] { new Vector2(.5f, .3f) });
    Entity.AddComponent<Trail>().Lifetime = 2;
}
protected override void OnDestroy() { icon?.Release(); image?.Release(); })",
             "create",
             {{"kind", "spriteanim"}, {"path", "Hero.spriteanim"}, {"source", "Art/Hero"}}},
            {"editing_2d",
             "In the live editor use set_viewport with twoD true and gizmo rectangle. Set snap and pixels for pixel "
             "placement. Read viewport for image dimensions. pick_2d takes x and y from the top left in image pixels "
             "and returns hits front first. Pass entities to align_2d, distribute_2d or order_2d. Use rectangle_2d "
             "with entities and "
             "action resize (handle right, top_left etc.) or pivot for x,y offsets in units. Use action place for "
             "absolute x,y and snap true to use viewport snapping. The vertical axis "
             "points up, along Y in XY or negative Z in XZ. Set twoD false to restore the previous camera.",
             "search",
             {{"query", "2d"}}},
            {"sprite_animation",
             "Create a .spriteanim from pictures or imported sprites. Read value, write its YAML with the revision and "
             "save. Use "
             "simulate with player and samples, or capture with animation and out for a strip.",
             "create",
             {{"kind", "spriteanim"}, {"path", "Hero.spriteanim"}, {"source", "Art/Hero"}}},
            {"timeline",
             "Create a timeline asset, bind entities to the player and use simulate to sample it without sound.",
             "describe",
             {{"kind", "timeline"}}},
            {"pictures",
             "Capture the game during Play. For a UI picture pass the .kui asset and inspect overflow, outside and "
             "overlaps.",
             "capture",
             {{"asset", "Counter.kui"}, {"size", "640x360"}}},
            {"sound",
             "Import a clip, then use its product ID with add_sound. During offline Play use play_mix to listen to a "
             "fixed number of frames.",
             "add_sound",
             {{"entity", "Lamp"}, {"clip", "0000000000000001:0000000000000001"}}},
            {"tests",
             "Build scripts before listing game tests. Filter by name to run them. During Play queue input and advance "
             "with play_step.",
             "test_run",
             {{"list", true}}},
            {"conflicts",
             "Read again when a revision changes. Compare your intended fields with the new values. Let the user "
             "finish unsaved edits before retrying.",
             "read",
             {{"asset", "Stage.material"}}},
            {"project tools",
             fullAccess ?
                 "Build scripts, then search for project. and describe a method. Use [AgentTool] on a public static "
                 "method with AgentContext first. C# can do anything you can. Undo covers only scene and asset changes "
                 "through editor operations." :
                 "Project code requires --access all and approval in a connected editor. Only run trusted code.",
             fullAccess ? "cs_run" : "search",
             fullAccess ? J {{"code", "return context.Call(\"components\");"}} : J {{"query", "project."}}},
            {"access",
             "Read inspects, edit changes documents, run also builds and plays, and all permits unrestricted C#.",
             "describe",
             {{"name", "play_start"}}}};
        J          names = J::array(), rows = J::array();
        const auto topic = args.value("topic", ""), query = args.value("query", "");
        const auto offset = args.value("offset", 0u), limit = args.value("limit", unsigned(std::size(topics)));
        unsigned   total = 0;
        for (const auto& item : topics)
        {
            names.push_back(item.Name);
            if ((!topic.empty() && topic != item.Name) ||
                (std::string(item.Name) + " " + item.Text + " " + item.Operation).find(query) == std::string::npos)
                continue;
            if (total++ < offset || rows.size() >= limit)
                continue;
            auto entry = std::find_if(
                catalog.begin(), catalog.end(), [&](const J& def) { return def.at("name") == item.Operation; });
            if (entry == catalog.end())
                throw std::logic_error(std::string("Missing guide operation ") + item.Operation);
            const auto& schema   = entry->at("schema");
            J           input    = J::object();
            auto        required = schema.at("required");
            if (schema.contains("anyOf"))
                for (const auto& branch : schema.at("anyOf"))
                {
                    const auto& keys = branch.at("required");
                    if (std::all_of(keys.begin(), keys.end(), [&](const J& key) {
                            return item.Values.contains(key.get<std::string>());
                        }))
                    {
                        required = keys;
                        break;
                    }
                }
            for (const auto& [key, field] : schema.at("properties").items())
            {
                if (!item.Values.contains(key) && !field.contains("default") &&
                    std::find(required.begin(), required.end(), key) == required.end())
                    continue;
                const auto type = field.value("type", "");
                if (field.contains("enum"))
                    input[key] = field.at("enum").front();
                else if (item.Values.contains(key) && (type.empty() || type == item.Values.at(key).type_name()))
                    input[key] = item.Values.at(key);
                else if (field.contains("default"))
                    input[key] = field.at("default");
                else if (type == "array")
                    input[key] = J::array();
                else if (type == "object")
                    input[key] = J::object();
                else if (type == "boolean")
                    input[key] = false;
                else if (type == "number" || type == "integer")
                    input[key] = field.value("minimum", J(1));
                else
                    input[key] = key;
            }
            rows.push_back({{"topic", item.Name},
                            {"text", item.Text},
                            {"example", {{"name", entry->at("name")}, {"args", input}}}});
        }
        return {{"topics", names}, {"items", rows}, {"total", total}};
    }
} // namespace Kans
