#include "AssetDocuments.h"
#include "Kans3D/Tiles/TileSet.h"
#include <cstring>
#include <set>
#include <thread>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Importer/Material/ShaderProgramSource.h"
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/MaterialParameterCollection.h"
#include "Kans3D/Asset/Runtime/SpriteAsset.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/Runtime/TextureData.h"
#include "Kans3D/Asset/SourceAssetMetaSerializer.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/PathResolution.h"
#include "Kans3D/Core/FileSystem/ToolPicture.h"
#include "Kans3D/Core/Log/Log.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Kans3D/Project/ModelMaterialOperations.h"
#include "Kans3D/Project/SourceTransaction.h"
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Script/ScriptEngine.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/Timeline/TimelineProduct.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../../../../Kans3D/vendor/GLFW/deps/stb_image_write.h"
#include "AssetFields.h"
#include "KansEditorCore/Components/MaterialAssignment.h"
#include "KansEditorCore/Animation/ControllerEditing.h"
#include "EditorAssetImportService.h"
#include "KansEditorCore/Agent/EditorLink.h"
#include "KansEditorCore/Panels/ContentBrowser/AssetFileOperations.h"
#include "KansEditorCore/Scene/SceneOperations.h"
#include "SourceEditing.h"
#include "SpriteSequences.h"
#include "KansEditorCore/Timeline/TimelineEditing.h"
#include "KansEditorCore/UI/SourceBuild.h"

namespace Kans
{
    void SetVectorParameter(MaterialParameterDefinition& parameter, bool vector)
    {
        parameter.Type = vector ? MaterialParameterType::Vec4 : MaterialParameterType::Scalar;
        if (!vector)
            parameter.Default = glm::vec4(parameter.Default.x, 0, 0, 0);
    }

    namespace fs = std::filesystem;
    namespace
    {
        using J = nlohmann::json;

        void Require(bool ok, const std::string& message)
        {
            if (!ok)
                throw std::invalid_argument(message);
        }

        template<class T>
        T Checked(std::variant<T, AssetError> result)
        {
            if (auto* error = std::get_if<AssetError>(&result))
                throw std::invalid_argument(error->Message);
            return std::get<T>(std::move(result));
        }

        constexpr auto Conflict = "File changed on disk. Revert to load the changes.";

        std::string StringField(const J& args, const char* key)
        {
            Require(args.contains(key) && args.at(key).is_string(), std::string(key) + " must be text");
            return args.at(key).get<std::string>();
        }

        uint64_t SourceSizeLimit(const fs::path& file)
        {
            const auto ext = file.extension();
            if (ext == ".spriteanim" || ext == ".tileset")
                return 64 * 1024 * 1024;
            if (ext == ".kui" || ext == ".kuistyle" || ext == ".kstrings")
                return 16 * 1024 * 1024;
            return (ext == ".vfxmodule" || ext == ".vfxemitter" || ext == ".vfxsystem" || ext == ".vfxfield" ||
                    ext == ".cloth" || ext == ".ragdoll") ?
                       128 * 1024 * 1024 :
                       1024 * 1024;
        }

        std::string ReadSource(const fs::path& file)
        {
            const auto data = Checked(ReadProductFile(file, SourceSizeLimit(file)));
            if (data.empty())
                return {};
            return {reinterpret_cast<const char*>(data.data()), data.size()};
        }

        MaterialSource Parse(const std::string& text)
        {
            return Checked(ParseMaterialSource(reinterpret_cast<const std::byte*>(text.data()), text.size()));
        }

        J Values(const MaterialSource& source)
        {
            J values = {{"name", source.Name},
                        {"parameters", J::object()},
                        {"textures", J::object()},
                        {"render", J::object()},
                        {"disabled_passes", source.DisabledPasses}};
            if (source.Parent.IsValid())
                values["parent"] = source.Parent.ToString();
            else
            {
                values["shader"] = source.Shader.IsValid() ? source.Shader.ToString() : "";
                values["render"] = {{"receive_shadows", true}, {"temporal", "default"}};
            }
            const YAML::Node root = YAML::Load(SerializeMaterialSource(source));
            if (const YAML::Node render = root["render"])
                for (const auto& item : render)
                {
                    const auto key = item.first.as<std::string>();
                    if (key == "double_sided" || key == "receive_shadows")
                        values["render"][key] = item.second.as<bool>();
                    else if (key == "alpha_cutoff")
                        values["render"][key] = item.second.as<float>();
                    else
                        values["render"][key] = item.second.as<std::string>();
                }
            for (const auto& [key, data] : source.Parameters)
                values["parameters"][key] = data.size() == 1 ? J(data.front()) : J(data);
            for (const auto& [key, id] : source.Textures)
                values["textures"][key] = id.IsValid() ? J(id.ToString()) : J(nullptr);
            return values;
        }

        J Description(const MaterialSchema& schema)
        {
            J fields = {{"name", "string"},
                        {"shader", "Shader or empty for Standard"},
                        {"parent", "Material"},
                        {"disabled_passes", "array of unique pass names"},
                        {"render.alpha_mode", {"opaque", "mask", "blend", "dithered", "additive", "premultiplied"}},
                        {"render.temporal", {"default", "reactive", "composition"}},
                        {"render.alpha_cutoff", {{"minimum", 0}}},
                        {"render.double_sided", "boolean"},
                        {"render.receive_shadows", "boolean"}};
            for (const auto& param : schema.Parameters)
            {
                auto& field      = fields["parameters." + param.Name];
                field["count"]   = param.ValueCount();
                const auto it    = schema.Defaults.find(param.Name);
                field["default"] = it == schema.Defaults.end() ? std::vector<double>(param.ValueCount()) : it->second;
                if (param.Hint && param.Hint->Type == ShaderParameterHint::Kind::Range)
                {
                    field["minimum"] = param.Hint->Min;
                    field["maximum"] = param.Hint->Max;
                }
            }
            for (const auto& name : schema.Textures)
                fields["textures." + name] = "Texture or null to clear";
            return {{"kind", "material"},
                    {"fields", fields},
                    {"defaults", Values({})},
                    {"example",
                     {{"op", "write"},
                      {"asset", "Stage.material"},
                      {"revision", "<read revision>"},
                      {"path", "parameters.Roughness"},
                      {"value", 0.4}}}};
        }

        struct MaterialView
        {
            Ref<const ShaderDataAsset>    Shader;
            std::optional<MaterialSource> Parent;
            MaterialSchema                Schema;

            MaterialView(const MaterialSource& source, AssetManager* assets, const MaterialData* staged = nullptr)
            {
                AssetID                      shader = source.Shader;
                Ref<const MaterialDataAsset> parent;
                if (staged)
                    shader = staged->Shader;
                else if (source.Parent.IsValid())
                {
                    Require(assets, "A parent material needs the project asset manager");
                    parent = Checked(assets->Load<MaterialDataAsset>(source.Parent));
                    shader = parent->GetData().Shader;
                }
                if (shader.IsValid() && !IsStandardShader(shader))
                {
                    Require(assets, "A custom shader needs the project asset manager");
                    Shader = Checked(assets->Load<ShaderDataAsset>(shader));
                }
                if (parent || staged)
                    Parent = Checked(EditableMaterial(staged ? *staged : parent->GetData(),
                                                      Shader ? Shader->GetData() : GetStandardShader()));
                Schema = Checked(DescribeMaterial(Data()));
            }

            const ShaderData* Data() const { return Shader ? &Shader->GetData() : nullptr; }

            MaterialData Validate(const MaterialSource& source) const
            {
                const auto effective = Parent ? Checked(ApplyMaterialOverrides(*Parent, source, Data())) : source;
                return Checked(ResolveMaterialSource(effective, Data()));
            }
        };

    } // namespace

    J SourceEditing::Reference(const J& rows, const std::string& key, const std::string& type)
    {
        J match;
        for (const auto& row : rows)
        {
            const auto path = row.at("source_path").get<std::string>();
            if (row.at("id") != key && (!row.contains("alias") || row.at("alias") != key) && path != key &&
                fs::u8path(path).stem().u8string() != key)
                continue;
            if (row.at("type") != type)
                continue;
            Require(match.is_null(), "Ambiguous " + type + " " + key + ". Use a product ID");
            match = row;
        }
        if (match.is_null() || match.at("id").get<std::string>().empty())
        {
            size_t      score = SIZE_MAX;
            std::string closest;
            for (const auto& row : rows)
                if (row.at("type") == type)
                {
                    const auto path     = row.at("source_path").get<std::string>();
                    const auto distance = YamlFields::Distance(key, path);
                    if (distance < score)
                        score = distance, closest = path;
                }
            throw std::invalid_argument("Expected a built " + type + " at " + key +
                                        ". Check its type or import it first" +
                                        (closest.empty() ? "" : ". Did you mean " + closest + "?"));
        }
        return match;
    }

    namespace
    {
        using SourceEditing::Reference;
        void Edit(J& values, const J& fields, const J& args, const std::string& op, const J& rows)
        {
            const auto path = StringField(args, "path");
            if (!fields.contains(path))
            {
                std::string best;
                size_t      score = SIZE_MAX;
                for (const auto& item : fields.items())
                {
                    const auto distance = YamlFields::Distance(path.substr(0, 128), item.key());
                    if (distance < score)
                    {
                        best  = item.key();
                        score = distance;
                    }
                }
                throw std::invalid_argument("Unknown material field " + path + ". Did you mean " + best + "?");
            }
            const auto dot   = path.find('.');
            auto&      group = dot == path.npos ? values : values.at(path.substr(0, dot));
            const auto key   = path.substr(dot + 1);
            if (op == "remove")
            {
                Require(group.contains(key), "No override at " + path);
                if (dot == path.npos || (path.rfind("render.", 0) == 0 && !values.contains("parent")))
                    throw std::invalid_argument("Remove a parameter, texture or instance render override");
                group.erase(key);
                return;
            }
            Require(op != "add" || !group.contains(key), "Already set. Use write for " + path);
            J           value = args.at("value");
            const auto& field = fields.at(path);
            if (path == "parent" || path == "shader" || path.rfind("textures.", 0) == 0)
            {
                if (path == "parent")
                    values.erase("shader");
                if (path == "shader")
                    Require(!values.contains("parent"), "An instance inherits its shader from its parent");
                if (path.rfind("textures.", 0) == 0 && value.is_null())
                {
                    if (values.contains("parent"))
                        group[key] = nullptr;
                    else
                        group.erase(key);
                    return;
                }
                Require(value.is_string(), path + " needs an asset path or ID");
                if (!(path == "shader" && value == ""))
                    value = Reference(rows,
                                      value.get<std::string>(),
                                      path == "parent" ? "Material" :
                                      path == "shader" ? "Shader" :
                                                         "Texture")
                                .at("id");
            }
            else if (field.is_object())
            {
                const auto count = field.value("count", size_t(1));
                Require((value.is_number() && count == 1) ||
                            (value.is_array() && value.size() == count && field.contains("count")),
                        path +
                            (count == 1 ? " needs one number" :
                                          " needs an array of " + std::to_string(count) + " numbers") +
                            ". Use describe with kind material for the field type");
                for (const auto& number : value)
                    Require(number.is_number() && (!field.contains("minimum") || number >= field.at("minimum")) &&
                                (!field.contains("maximum") || number <= field.at("maximum")),
                            path + " cannot use " + number.dump() + ". Expected " + field.dump());
            }
            else if (field.is_array())
                Require(std::find(field.begin(), field.end(), value) != field.end(), path + " allows " + field.dump());
            else if (path == "disabled_passes")
                Require(value.is_array() &&
                            std::all_of(value.begin(), value.end(), [](const J& entry) { return entry.is_string(); }),
                        "Use an array of pass names");
            else
                Require(field == value.type_name(), path + " expects " + field.dump());
            group[key] = std::move(value);
        }

        struct AssetContext
        {
            AssetDocuments&                                      Tools;
            Scene*                                               World;
            const fs::path&                                      Root;
            const fs::path&                                      File;
            const std::string&                                   Path;
            std::function<const J&()>                            Products;
            std::function<const AssetDocument*(const fs::path&)> Lookup;
            bool                                                 Staging;
        };

        std::string NewMaterialText(MaterialSource source, const std::string& name)
        {
            source.Name = name;
            return SerializeMaterialSource(source);
        }

        // The caller owns history and saves. Return a snapshot only for a successful edit.
        std::optional<std::string> MaterialOperation(const AssetContext& context,
                                                     const std::string&  op,
                                                     const J&            args,
                                                     const std::string&  current,
                                                     J&                  result)
        {
            auto& tools   = context.Tools;
            auto  parents = [&](AssetID id) {
                std::vector<MaterialSource> chain;
                std::set<std::string>       visited {context.Path};
                while (id.IsValid())
                {
                    const auto row    = Reference(context.Products(), id.ToString(), "Material");
                    const auto parent = row.at("source_path").get<std::string>();
                    Require(visited.insert(parent).second, "Material parent cycle at " + parent);
                    const AssetPath parentPath(fs::u8path(parent));
                    if (parentPath.GetPath().extension() != ".material")
                        break; // A model's embedded material has no authored parent.
                    const auto location =
                        ResolvePath(tools.Resolve ? tools.Resolve(parentPath) : context.Root / parentPath.GetPath());
                    Require(location != context.File, "A material cannot inherit from itself");
                    const auto* open = context.Lookup(location);
                    chain.push_back(Parse(open && !open->Current.empty() ? open->Current : ReadSource(location)));
                    id = chain.back().Parent;
                }
                return chain;
            };
            if (op == "create")
            {
                MaterialSource created;
                if (args.contains("source"))
                {
                    const auto row = Reference(context.Products(), StringField(args, "source"), "Material");
                    created.Parent = AssetID::FromString(row.at("id").get<std::string>());
                    parents(created.Parent);
                    if (fs::u8path(row.at("source_path").get<std::string>()).extension() != ".material")
                    {
                        Require(tools.Imports, "Open a project to read embedded materials");
                        created = Checked(EmbeddedMaterialSource(*tools.Imports->GetRuntimeAssetRegistry(),
                                                                 tools.Imports->GetProductDirectory(),
                                                                 created.Parent,
                                                                 EditorAssetTarget));
                    }
                }
                return NewMaterialText(std::move(created), context.File.stem().u8string());
            }

            Require(op != "simulate" && op != "reorder", "Choose an .animcontroller for " + op);
            auto  source  = Parse(current);
            auto* manager = tools.Assets ? tools.Assets() : nullptr;
            auto  viewFor = [&](const MaterialSource& material) {
                std::optional<MaterialData> resolved;
                if (context.Staging)
                {
                    const auto chain = parents(material.Parent);
                    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
                        resolved = MaterialView(*it, manager, resolved ? &*resolved : nullptr).Validate(*it);
                }
                return MaterialView(material, manager, resolved ? &*resolved : nullptr);
            };
            auto view = viewFor(source);
            if (op == "describe")
                result = Description(view.Schema);
            else if (op == "capture")
            {
                Require(bool(tools.Preview), "Material preview requires a renderer");
                result = tools.Preview(view.Validate(source), view.Data(), args);
            }
            else if (op == "read")
            {
                const auto values = Values(source);
                if (args.contains("path"))
                {
                    const auto key = StringField(args, "path");
                    const auto dot = key.find('.');
                    result["value"] =
                        dot == key.npos ? values.at(key) : values.at(key.substr(0, dot)).at(key.substr(dot + 1));
                }
                else
                    result["value"] = values;
                if (view.Parent)
                    result["inherited"] = Values(*view.Parent);
                if (args.value("uses", false))
                {
                    Require(context.World, "Open a scene to list material slots");
                    const auto id = AssetID::FromString(
                        Reference(context.Products(), context.Path, "Material").at("id").get<std::string>());
                    result["uses"] = J::array();
                    for (const auto& use : FindMaterialUses(*context.World, id, manager))
                        result["uses"].push_back({{"entity", std::to_string(uint64_t(use.Entity))},
                                                  {"name", use.EntityName},
                                                  {"slot", use.Slot},
                                                  {"slotName", use.SlotName},
                                                  {"overridden", use.Overridden}});
                }
            }
            else if (op == "validate" || op == "save")
            {
                if (!context.Staging)
                    parents(source.Parent);
                view.Validate(source);
                result["valid"] = true;
            }
            else
            {
                auto       values    = Values(source);
                const auto field     = StringField(args, "path");
                const bool reference = field == "shader" || field == "parent" || field.rfind("textures.", 0) == 0;
                Edit(values, Description(view.Schema).at("fields"), args, op, reference ? context.Products() : J {});
                values["magic"]   = "KansMaterial";
                values["version"] = 4;
                auto next         = Parse(values.dump());
                if (!context.Staging)
                    parents(next.Parent);
                auto candidate = viewFor(next);
                if (field == "shader")
                    next = DeclaredValues(std::move(next), candidate.Schema);
                candidate.Validate(next);
                return SerializeMaterialSource(next);
            }

            return {};
        }

        std::optional<std::string> ControllerOperation(const AssetContext& context,
                                                       const std::string&  op,
                                                       const J&            args,
                                                       const std::string&  current,
                                                       J&                  result)
        {
            if (op == "create")
            {
                Require(!args.contains("source"), "Create a controller without a material source");
                return ControllerSourceText(NewController());
            }
            return ControllerTool(op,
                                  args,
                                  current,
                                  result,
                                  context.Tools.Assets ? context.Tools.Assets() : nullptr,
                                  [&](const std::string& key, const std::string& type) {
                                      return AssetID::FromString(
                                          Reference(context.Products(), key, type).at("id").get<std::string>());
                                  });
        }

        J DescribeCollection()
        {
            return {
                {"kind", "collection"},
                {"fields",
                 {{"name",
                   "Identifier, up to 64 ASCII letters, digits or underscores. Start with a letter or underscore."},
                  {"parameters", "Up to 64 unique names. Use parameters[0].default to change a value."},
                  {"parameters[].type", {"Scalar", "Vec4"}},
                  {"parameters[].range", "[minimum, maximum] or null"}}},
                {"defaults", {{"name", "Collection"}, {"parameters", J::array()}}},
                {"example", {{"op", "add"}, {"path", "parameters"}, {"value", {{"name", "Wind"}, {"default", 0.5}}}}}};
        }

        std::string CollectionText(const MaterialParameterCollection& data)
        {
            return Checked(SerializeMaterialParameterCollection(data)) + '\n';
        }

        std::optional<std::string> CollectionOperation(const AssetContext& context,
                                                       const std::string&  op,
                                                       const J&            args,
                                                       const std::string&  current,
                                                       J&                  result)
        {
            if (op == "describe")
            {
                result = DescribeCollection();
                return {};
            }
            MaterialParameterCollection data;
            if (op == "create")
            {
                Require(!args.contains("source"), "Create a collection without a source");
                data.Name = context.File.stem().u8string();
                if (!IsMaterialParameterName(data.Name))
                    data.Name = "Collection";
                return CollectionText(data);
            }
            data = Checked(ParseMaterialParameterCollection(current));
            if (op == "validate" || op == "save")
            {
                result["issues"] = J::array();
                return {};
            }
            Require(op != "capture" && op != "simulate", "Use validate for a parameter collection");
            J values = {{"name", data.Name}, {"parameters", J::array()}};
            for (const auto& p : data.Parameters)
            {
                const bool vector = p.Type == MaterialParameterType::Vec4;
                values["parameters"].push_back(
                    {{"name", p.Name},
                     {"type", vector ? "Vec4" : "Scalar"},
                     {"default",
                      vector ? J::array({p.Default.x, p.Default.y, p.Default.z, p.Default.w}) : J(p.Default.x)},
                     {"range", p.Range ? J::array({p.Range->x, p.Range->y}) : J(nullptr)}});
            }
            const auto path = args.value("path", "collection");
            Require(!path.empty(), "Choose collection, name or parameters");
            auto field = AssetFields::Find(values, path, false, "collection");
            if (op == "read")
            {
                result["value"] = *field.Value;
                return {};
            }
            auto& list = values.at("parameters");
            if (op == "add" || op == "reorder")
            {
                Require(path == "parameters", "Choose parameters for " + op);
                if (op == "add")
                    list.push_back(args.at("value"));
                else
                    AssetFields::MoveItem(list, args);
            }
            else if (op == "remove")
            {
                if (field.Parent == &list)
                    list.erase(field.Index);
                else
                {
                    Require(field.Key == "range", "Remove a parameter by index or its range");
                    *field.Value = nullptr;
                }
            }
            else
            {
                Require(field.Parent && field.Value != &list, "Write a field such as parameters[0].name");
                if (field.Key == "type" && field.Parameter < data.Parameters.size() && args.at("value") != *field.Value)
                {
                    auto& p = data.Parameters[field.Parameter];
                    SetVectorParameter(p, args.at("value") == "Vec4");
                    (*field.Parent)["default"] =
                        p.Type == MaterialParameterType::Vec4 ? J::array({p.Default.x, 0, 0, 0}) : J(p.Default.x);
                }
                *field.Value = args.at("value");
            }
            data.Name = StringField(values, "name");
            Require(IsMaterialParameterName(data.Name),
                    DescribeCollection().at("fields").at("name").get<std::string>());
            Require(list.size() <= MaterialParameterLimit, "A collection holds up to 64 parameters");
            data.Parameters.clear();
            const J keys = {{"name", nullptr}, {"type", nullptr}, {"default", nullptr}, {"range", nullptr}};
            for (const auto& item : list)
            {
                for (const auto& entry : item.items())
                    Require(keys.contains(entry.key()),
                            "Unknown parameter field " + entry.key() + AssetFields::Suggest(entry.key(), keys));
                MaterialParameterDefinition p;
                p.Name = StringField(item, "name");
                Require(IsMaterialParameterName(p.Name),
                        "Invalid parameter '" + p.Name + "'. Use an identifier up to 64 characters");
                const auto type = item.value("type", "Scalar");
                Require(type == "Scalar" || type == "Vec4", "Choose Scalar or Vec4 for " + p.Name);
                SetVectorParameter(p, type == "Vec4");
                auto number = [&](const J& v) {
                    Require(v.is_number(), "Use a number for " + p.Name);
                    return v.get<float>();
                };
                if (item.contains("default"))
                {
                    const auto& v = item.at("default");
                    if (type == "Scalar")
                        p.Default.x = number(v);
                    else
                    {
                        Require(v.is_array() && v.size() == 4, "Use four numbers for " + p.Name);
                        for (int i = 0; i < 4; ++i)
                            p.Default[i] = number(v[i]);
                    }
                }
                if (item.contains("range") && !item.at("range").is_null())
                {
                    const auto& v = item.at("range");
                    Require(v.is_array() && v.size() == 2, "Use [minimum, maximum] for " + p.Name);
                    p.Range = glm::vec2(number(v[0]), number(v[1]));
                    Require(p.Range->x <= p.Range->y, "Minimum exceeds maximum for " + p.Name);
                }
                data.Parameters.push_back(p);
            }
            return CollectionText(data);
        }

        struct AssetAdapter
        {
            const char* Kind;
            const char* Extension;
            std::string (*Normalize)(const std::string&);
            J (*Describe)();
            std::optional<std::string> (
                *Apply)(const AssetContext&, const std::string&, const J&, const std::string&, J&);
        };

        template<EditableSource Kind>
        AssetAdapter SourceAdapter(const char* name)
        {
            return {name,
                    SourceExtensions[size_t(Kind)],
                    [](const std::string& text) { return SourceEditing::Get(Kind).Snapshot(text); },
                    [] { return SourceEditing::Describe(Kind); },
                    [](const AssetContext& context,
                       const std::string&  op,
                       const J&            args,
                       const std::string&  current,
                       J&                  result) {
                        SourceEditing::Access access {
                            context.File,
                            context.Tools,
                            [&](const std::string& key, const std::string& type) {
                                return AssetID::FromString(
                                    Reference(context.Products(), key, type).at("id").get<std::string>());
                            },
                            [&](AssetID id, const std::string& type) {
                                const auto      row = Reference(context.Products(), id.ToString(), type);
                                const AssetPath path(fs::u8path(row.at("source_path").get<std::string>()));
                                const auto file = ResolvePath(context.Tools.Resolve ? context.Tools.Resolve(path) :
                                                                                      context.Root / path.GetPath());
                                if (const auto* doc = context.Lookup(file); doc && !doc->Current.empty())
                                    return doc->Current;
                                return ReadSource(file);
                            },
                            result};
                        return SourceEditing::Apply(Kind, access, op, args, current, result);
                    }};
        }

        template<EditableSource Kind>
        AssetAdapter ShaderAdapter(const char* name)
        {
            return {name,
                    SourceExtensions[size_t(Kind)],
                    [](const std::string& text) { return text; },
                    []() -> J {
                        return {{"extension", SourceExtensions[size_t(Kind)]},
                                {"fields", {{"source", "string"}}},
                                {"description", "Pass shader text in value. Save to compile with project includes."}};
                    },
                    [](const AssetContext&, const std::string& op, const J& args, const std::string& current, J& result)
                        -> std::optional<std::string> {
                        if (op == "describe")
                        {
                            result["fields"] = {{"source", "string"}};
                            return {};
                        }
                        Require(op == "create" || args.value("path", "source") == "source", "Choose path source");
                        if (op == "read")
                        {
                            result["value"] = current;
                            return {};
                        }
                        Require(op == "create" || op == "write" || op == "save" || op == "validate",
                                "Use write with path source to edit shader text");
                        const auto text = op == "write" || op == "create" ? StringField(args, "value") : current;
                        Require(!text.empty() && text.find('\0') == text.npos, "Expected nonempty shader text");
                        if constexpr (Kind == EditableSource::ShaderProgram)
                        {
                            Checked(ParseShaderProgramSource(text));
                            Checked(ParseShaderProgramDomain(text));
                            Checked(ParseShaderOutputSpace(text));
                            Checked(ParseShaderProgramPasses(text));
                            Checked(ParseShaderProgramDefaults(text));
                            Checked(ParseShaderProgramHints(text));
                            Checked(ParseShaderProgramGroups(text));
                            Checked(ParseShaderProgramTextureFallbacks(text));
                        }
                        if (op == "validate")
                        {
                            result["compiled"] = false;
                            result["message"]  = "Save and import to check compilation";
                            return {};
                        }
                        if (op == "save")
                            return {};
                        return text;
                    }};
        }

        void CaptureSpriteStrip(AssetManager& assets, const SpriteMovement& clip, const fs::path& output)
        {
            CheckPngOutput(output, {});
            Require(!fs::exists(output), "Choose a new strip file");
            std::vector<Ref<const SpriteAsset>> frames;
            size_t                              width = 0, height = 0;
            for (const auto& f : clip.Frames)
            {
                auto frame = Checked(assets.Load<SpriteAsset>(f.Sprite));
                frames.push_back(frame);
                width += frame->Region.Rect.z;
                height = std::max(height, size_t(frame->Region.Rect.w));
            }
            Require(width && height && width <= size_t(INT_MAX) / 4 / height, "The strip exceeds the PNG encoder size");
            std::vector<std::byte>  rgba(width * height * 4);
            size_t                  x = 0;
            Ref<const TextureAsset> previous;
            TextureData             decoded;
            for (auto& frame : frames)
            {
                auto        texture = Checked(assets.Load<TextureAsset>(frame->Texture));
                const auto& source  = texture->GetData();
                if (source.Format != TexturePixelFormat::RGBA8 && texture != previous)
                    decoded = Checked(DecodeTextureBlocks(source, 1));
                previous          = texture;
                const auto& image = source.Format == TexturePixelFormat::RGBA8 ? source : decoded;
                auto        r     = frame->Region.Rect;
                Require(image.Format == TexturePixelFormat::RGBA8 && !image.Mips.empty() &&
                            size_t(r.x) + r.z <= image.Width && size_t(r.y) + r.w <= image.Height &&
                            image.Mips.front().Pixels.size() >= size_t(image.Width) * image.Height * 4,
                        "Strip capture needs an RGBA8 sprite picture");
                for (size_t y = 0; y < r.w; ++y)
                {
                    auto row = image.Origin == TextureOrigin::TopLeft ? r.y + y : image.Height - 1 - r.y - y;
                    std::memcpy(rgba.data() + 4 * (y * width + x),
                                image.Mips.front().Pixels.data() + 4 * (row * image.Width + r.x),
                                4 * size_t(r.z));
                }
                x += r.z;
            }
            SavePngOutput(output, stbi_write_png_to_func, int(width), int(height), 4, rgba.data(), int(width * 4));
        }
        std::optional<std::string> SpriteOperation(const AssetContext& context,
                                                   const std::string&  op,
                                                   const J&            args,
                                                   const std::string&  current,
                                                   J&                  result)
        {
            if (op == "create" && args.contains("source"))
            {
                Require(context.Tools.Imports, "A project is required for sprite sources");
                auto               folder = fs::u8path(StringField(args, "source"));
                std::set<fs::path> files;
                if (args.contains("value"))
                    for (const auto& file : args.at("value"))
                        files.insert(fs::u8path(file.get<std::string>()));
                std::vector<EditorAssetImportService::PictureBatch> batches;
                auto&                                               imports = *context.Tools.Imports;
                PlanSpritePictures(imports, folder, files, nullptr, batches);
                Require(!context.Staging || batches.empty(), "Prepare pictures as sprites before a batch edit");
                for (auto& batch : batches)
                {
                    Checked(imports.StartPictures(std::move(batch)));
                    while (!Checked(imports.Poll()))
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    auto result = Checked(imports.GetSnapshot());
                    if (result.Error)
                        throw std::runtime_error(result.Error->Message);
                    if (result.SessionError)
                        throw std::runtime_error(result.SessionError->Message);
                    Require(result.State == EditorAssetImportState::Succeeded, "Preparing sprites was cancelled");
                }
                SpriteAnimation data;
                if (files.empty())
                    data.Folder = folder.generic_u8string();
                for (auto& seq : SpriteSequences(context.Tools.Imports->GetKnownSources(), folder, files))
                {
                    result["animations"].push_back(
                        {{"name", seq.Movement.Name}, {"count", seq.Movement.Frames.size()}, {"gaps", seq.Gaps}});
                    data.Animations.push_back(std::move(seq.Movement));
                }
                Require(!data.Animations.empty(), "No imported sprites in " + folder.generic_u8string());
                return data.Encode();
            }
            if (op == "create" && !args.contains("value"))
                return SpriteAnimation().Encode();
            if (op == "create" || op == "write")
            {
                const auto& value = args.at("value");
                return SpriteAnimation::Decode(value.is_string() ? value.get<std::string>() : value.dump())->Encode();
            }
            auto library = SpriteAnimation::Decode(current);
            if (op == "read" || op == "describe")
                result["value"] = current;
            else if (op == "simulate")
            {
                SpriteClock clock;
                clock.Library = library;
                Require(clock.Play(args.value("player", "")), "Unknown sprite animation");
                for (const auto& sample : args.at("samples"))
                {
                    clock.Play(clock.Clip->Name);
                    clock.Step(sample.at("time").get<double>());
                    result["samples"].push_back(
                        {{"frame", clock.Frame}, {"sprite", clock.Display.ToString()}, {"finished", clock.Finished}});
                }
            }
            else if (op == "capture")
            {
                auto  clip   = library->Find(args.value("animation", ""));
                auto* assets = context.Tools.Assets ? context.Tools.Assets() : nullptr;
                Require(clip && assets, "Choose a loaded sprite animation");
                auto output = fs::absolute(fs::u8path(args.value("out", "strip.png")));
                CaptureSpriteStrip(*assets, *clip, output);
                result["out"] = output.generic_u8string();
            }
            else
                Require(op == "validate" || op == "save", "Use read, write, simulate or capture for sprite animations");
            return {};
        }
        const AssetAdapter Adapters[] = {
            {"tileset",
             ".tileset",
             [](const std::string& text) { return TileSet::Decode(text)->Encode(); },
             []() -> J { return {{"extension", ".tileset"}, {"value", TileSet().Encode()}}; },
             [](const AssetContext&, const std::string& op, const J& args, const std::string& current, J& result)
                 -> std::optional<std::string> {
                 if (op == "create" && !args.contains("value"))
                     return TileSet().Encode();
                 if (op == "write" || op == "create")
                 {
                     const auto& value = args.at("value");
                     return TileSet::Decode(value.is_string() ? value.get<std::string>() : value.dump())->Encode();
                 }
                 if (op == "read" || op == "describe")
                     result["value"] = current;
                 else
                     Require(op == "validate" || op == "save", "Use read or write for tile sets");
                 return {};
             }},
            {"spriteanim",
             ".spriteanim",
             [](const std::string& text) { return SpriteAnimation::Decode(text)->Encode(); },
             []() -> J { return {{"extension", ".spriteanim"}, {"value", SpriteAnimation().Encode()}}; },
             SpriteOperation},
            ShaderAdapter<EditableSource::ShaderProgram>("shaderprog"),
            ShaderAdapter<EditableSource::VertexShader>("vert"),
            ShaderAdapter<EditableSource::FragmentShader>("frag"),
            ShaderAdapter<EditableSource::ComputeShader>("comp"),
            SourceAdapter<EditableSource::VectorField>("vfxfield"),
            SourceAdapter<EditableSource::UI>("kui"),
            SourceAdapter<EditableSource::UIStyle>("kuistyle"),
            SourceAdapter<EditableSource::Strings>("kstrings"),
            SourceAdapter<EditableSource::VfxSystem>("vfxsystem"),
            SourceAdapter<EditableSource::VfxEmitter>("vfxemitter"),
            SourceAdapter<EditableSource::VfxModule>("vfxmodule"),
            SourceAdapter<EditableSource::AudioEvent>("audioevent"),
            SourceAdapter<EditableSource::AudioBus>("audiobus"),
            SourceAdapter<EditableSource::Attenuation>("audioattenuation"),
            SourceAdapter<EditableSource::MusicSet>("musicset"),
            SourceAdapter<EditableSource::PhysicsMaterial>("physmat"),
            SourceAdapter<EditableSource::Ragdoll>("ragdoll"),
            SourceAdapter<EditableSource::Cloth>("cloth"),
            SourceAdapter<EditableSource::Expression>("expression"),
            SourceAdapter<EditableSource::Action>("action"),
            SourceAdapter<EditableSource::Retarget>("retarget"),
            SourceAdapter<EditableSource::Volume>("volume"),
            SourceAdapter<EditableSource::RenderTexture>("rendertexture"),
            {"material",
             SourceExtensions[static_cast<size_t>(EditableSource::Material)],
             [](const std::string& disk) { return SerializeMaterialSource(Parse(disk)); },
             [] { return Description(Checked(DescribeMaterial(nullptr))); },
             MaterialOperation},
            {"collection",
             SourceExtensions[static_cast<size_t>(EditableSource::Collection)],
             [](const std::string& disk) { return CollectionText(Checked(ParseMaterialParameterCollection(disk))); },
             DescribeCollection,
             CollectionOperation},
            {"controller",
             SourceExtensions[static_cast<size_t>(EditableSource::Controller)],
             [](const std::string& disk) { return ControllerSnapshot(ParseControllerSource(disk)); },
             DescribeController,
             ControllerOperation},
            {"timeline",
             SourceExtensions[static_cast<size_t>(EditableSource::Timeline)],
             TimelineSnapshot,
             DescribeTimeline,
             [](const AssetContext& context,
                const std::string&  op,
                const J&            args,
                const std::string&  current,
                J&                  result) {
                 TimelineAccess access;
                 access.Path    = context.Path;
                 access.Resolve = [&](const std::string& key, const std::string& type) {
                     return AssetID::FromString(Reference(context.Products(), key, type).at("id").get<std::string>());
                 };
                 access.Draft = [&](AssetID id) -> Ref<const TimelineAsset> {
                     for (const auto& row : context.Products())
                         if (row.at("id") == id.ToString())
                         {
                             const AssetPath path(fs::u8path(row.at("source_path").get<std::string>()));
                             const auto      file =
                                 context.Tools.Resolve ? context.Tools.Resolve(path) : context.Root / path.GetPath();
                             if (const auto* doc = context.Lookup(ResolvePath(file)); doc && !doc->Current.empty())
                                 return CreateRef<TimelineAsset>(DecodeTimelineNode(YAML::Load(doc->Current)));
                         }
                     return {};
                 };
                 return TimelineTool(access,
                                     context.World,
                                     context.Tools.Assets ? context.Tools.Assets() : nullptr,
                                     context.Tools.Imports ? context.Tools.Imports->GetConfig().RootDirectory :
                                                             context.Root,
                                     op,
                                     args,
                                     current,
                                     result);
             }},
        };

        static_assert(std::size(Adapters) == std::size(SourceExtensions));

        std::string Choices(const char* AssetAdapter::* member)
        {
            std::string choices;
            for (const auto& adapter : Adapters)
            {
                if (!choices.empty())
                    choices += ", ";
                choices += adapter.*member;
            }
            return choices;
        }

        const AssetAdapter* AdapterFor(const fs::path& file)
        {
            for (const auto& adapter : Adapters)
                if (file.extension() == adapter.Extension)
                    return &adapter;
            return nullptr;
        }
    } // namespace

    AssetDocument AssetDocuments::Recover(const Path& file, const std::string& text)
    {
        const auto* adapter = AdapterFor(file);
        Require(adapter, "Unknown asset type for " + file.u8string());
        AssetDocument doc;
        auto          snapshot = adapter->Normalize(text);
        if (fs::exists(file))
        {
            const auto disk = ReadSource(file);
            doc.Reset(disk, adapter->Normalize(disk));
            doc.Commit(std::move(snapshot));
        }
        else
            doc.Current = std::move(snapshot);
        return doc;
    }

    void OpenControllerDocument(AssetDocument& doc, const fs::path& file)
    {
        const auto disk = ReadSource(file);
        doc.Reset(disk, ControllerSnapshot(ParseControllerSource(disk)));
    }

    void AssetDocument::Reset(std::string disk, std::string snapshot)
    {
        UserEdited = false;
        Timeline.reset();
        Undo.clear();
        Redo.clear();
        Current = std::move(snapshot);
        Saved   = Current;
        Disk    = std::move(disk);
        ++Generation;
    }

    void AssetDocument::Materialize()
    {
        if (Timeline)
        {
            Current = TimelineImporter::SerializeSource(*Timeline);
            Timeline.reset();
            UserEdited = UserEdited && Dirty();
        }
    }

    void AssetDocument::Record()
    {
        Undo.push_back(Timeline ? State(std::move(Timeline)) : State(std::move(Current)));
        if (Undo.size() > HistoryLimit)
            Undo.erase(Undo.begin());
        Redo.clear();
        ++Generation;
    }

    void AssetDocument::Commit(std::string snapshot)
    {
        if (snapshot == Current && !Timeline)
            return;
        Record();
        Current = std::move(snapshot);
    }

    void AssetDocument::Step(bool redo)
    {
        auto& from = redo ? Redo : Undo;
        auto& to   = redo ? Undo : Redo;
        Require(!from.empty(), redo ? "Nothing to redo" : "Nothing to undo");
        to.push_back(Timeline ? State(std::move(Timeline)) : State(std::move(Current)));
        if (auto text = std::get_if<std::string>(&from.back()))
            Current = std::move(*text);
        else
            Timeline = std::move(std::get<TimelineState>(from.back()));
        from.pop_back();
        ++Generation;
    }

    std::variant<bool, AssetError> CheckEditorSource(const fs::path& file, const std::string& expected)
    {
        std::error_code ec;
        const bool      replace = fs::exists(file, ec);
        if (ec)
            return AssetError {AssetErrorCode::IoError, file.u8string() + ". " + ec.message()};
        if (replace)
        {
            const auto limit = SourceSizeLimit(file);
            const auto disk  = ReadProductFile(file, expected.size() > limit ? expected.size() : limit);
            if (const auto* error = std::get_if<AssetError>(&disk))
                return *error;
            const auto& bytes = std::get<std::vector<std::byte>>(disk);
            if (bytes.size() != expected.size() ||
                (!bytes.empty() && std::memcmp(bytes.data(), expected.data(), bytes.size())))
                return AssetError {AssetErrorCode::IoError, Conflict};
        }
        return replace;
    }

    std::optional<AssetError> AssetDocument::WriteSource(const fs::path& file, const std::string& snapshot) const
    {
        auto checked = CheckEditorSource(file, Disk);
        if (auto* error = std::get_if<AssetError>(&checked))
            return *error;
        return WriteEditorSource(file, snapshot, std::get<bool>(checked));
    }

    std::optional<AssetError> AssetDocument::Save(const fs::path& file, std::string snapshot)
    {
        if (auto error = WriteSource(file, snapshot))
            return error;
        Commit(std::move(snapshot));
        UserEdited = false;
        Saved = Disk = Current;
        ++Generation;
        return {};
    }

    std::optional<AssetError>
    SaveEditorSource(AssetDocuments* sources, const fs::path& file, const std::string& text, bool replace)
    {
        if (sources && replace)
            if (auto* doc = sources->WorkingCopy(file, false); doc && !doc->Current.empty())
                return doc->Save(file, text);
        return WriteEditorSource(file, text, replace);
    }

    std::string AssetDocument::Revision() const
    {
        const auto    prefix = std::to_string(Generation) + "." + std::to_string(Disk.size()) + ".";
        ContentHasher hash;
        hash.Update(prefix.data(), prefix.size());
        hash.Update(Disk.data(), Disk.size());
        hash.Update(Current.data(), Current.size());
        return hash.Finish();
    }
    MaterialSource DeclaredValues(MaterialSource source, const MaterialSchema& schema)
    {
        for (auto it = source.Parameters.begin(); it != source.Parameters.end();)
            it = std::any_of(schema.Parameters.begin(),
                             schema.Parameters.end(),
                             [&](const auto& p) { return p.Name == it->first; }) ?
                     std::next(it) :
                     source.Parameters.erase(it);
        for (auto it = source.Textures.begin(); it != source.Textures.end();)
            it = std::find(schema.Textures.begin(), schema.Textures.end(), it->first) != schema.Textures.end() ?
                     std::next(it) :
                     source.Textures.erase(it);
        return source;
    }

    std::variant<std::filesystem::path, AssetError>
    CreateMaterialSource(const std::filesystem::path& directory, const std::string& stem, AssetID parent)
    {
        for (int index = 0; index < 1000; ++index)
        {
            MaterialSource source;
            source.Parent        = parent;
            const auto      name = stem + (index ? std::to_string(index) : std::string());
            const auto      file = directory / std::filesystem::u8path(name + ".material");
            std::error_code error;
            if (std::filesystem::exists(file, error))
                continue;
            if (error)
                return AssetError {AssetErrorCode::IoError, "Cannot check " + file.u8string() + ". " + error.message()};
            if (auto failure = WriteEditorSource(file, NewMaterialText(std::move(source), name), false))
                return *failure;
            return file;
        }
        return AssetError {AssetErrorCode::IoError, "All names for " + stem + " are taken. Choose another name."};
    }

    void AssetDocuments::ExtendCatalog(Json& catalog)
    {
        catalog.push_back({{"name", "validate"},
                           {"description", "Validate an asset working copy"},
                           {"access", "read"},
                           {"schema",
                            {{"type", "object"},
                             {"properties", J::object()},
                             {"required", {"asset"}},
                             {"additionalProperties", false}}}});
        catalog.push_back(
            {{"name", "simulate"},
             {"description",
              "Advance an animator controller once per sample. Set parameters before advancing to absolute time in "
              "seconds."},
             {"access", "read"},
             {"schema",
              {{"type", "object"},
               {"properties",
                {{"samples",
                  {{"type", "array"},
                   {"items",
                    {{"type", "object"},
                     {"properties", {{"time", {{"type", "number"}}}, {"parameters", {{"type", "object"}}}}},
                     {"required", {"time"}},
                     {"additionalProperties", false}}}}}}},
               {"required", {"asset", "samples"}},
               {"additionalProperties", false}}}});
        catalog.push_back({{"name", "explain"},
                           {"access", "read"},
                           {"description", "Measure an effect for duration seconds."},
                           {"schema",
                            {{"type", "object"},
                             {"properties", {{"duration", {{"type", "number"}}}}},
                             {"required", {"asset"}},
                             {"additionalProperties", false}}}});
        for (auto& entry : catalog)
        {
            const auto op = entry.at("name").get<std::string>();
            if (op == "batch")
            {
                entry["schema"]["properties"]["save"] = {{"type", "boolean"}};
                entry["description"] = "Edit assets and scene together. Use the starting revision on each asset step. "
                                       "Set save to persist all edited documents.";
            }
            if (!Handles(op, {{"asset", "example"}}))
                continue;
            auto& schema        = entry["schema"];
            auto& properties    = schema["properties"];
            properties["asset"] = {{"type", "string"}};
            if (entry["access"] == "edit" && op != "create")
                properties["revision"] = {{"type", "string"}};
            if (op == "create" || op == "add" || op == "remove" || op == "move" || op == "duplicate")
                properties["path"] = {{"type", "string"}};
            if (op == "create")
                properties["source"] = {{"type", "string"},
                                        {"description",
                                         "Material parent, embedded material ID, effect template, skeleton for "
                                         "ragdoll, mesh for cloth or clip for action or event."}};
            if (op == "describe")
                properties["kind"] = {{"type", "string"}};
            if (op == "open" || op == "create" || op == "describe" || op == "add" || op == "remove" || op == "move" ||
                op == "duplicate")
            {
                J alternatives = J::array({{{"required", schema.at("required")}}, {{"required", {"asset"}}}});
                if (op == "create")
                    alternatives.push_back({{"required", {"kind", "path"}}});
                if (op == "describe")
                    alternatives.push_back({{"required", {"kind"}}});
                schema["anyOf"]    = std::move(alternatives);
                schema["required"] = J::array();
            }
            if (op == "add" || op == "create")
                properties["value"] = J::object();
            if (op == "simulate")
            {
                properties["player"] = {{"type", "string"}};
                properties["fields"] = {{"type", "array"}, {"items", {{"type", "object"}}}};
                entry["description"] = "Sample a controller or evaluate a timeline silently. For timelines choose "
                                       "player, fields [{Binding,Path}] and samples [{time}] in seconds.";
            }
            if (op == "validate" || op == "capture")
                properties["locale"] = {{"type", "string"}};
            if (op == "simulate" || op == "validate")
                properties["skeleton"] = {{"type", "string"}};
            if (op == "read")
            {
                properties["uses"] = {{"type", "boolean"}};
                properties["from"]   = {{"type", "number"}};
                properties["to"]     = {{"type", "number"}};
                properties["stride"] = {{"type", "integer"}};
            }
            if (op == "move")
                properties["related"] = {{"type", "string"},
                                         {"enum", {"together", "alone"}},
                                         {"description", "Keep the group relative paths or move only this file."}};
            if (op == "capture")
            {
                properties["shape"] = {{"type", "string"}, {"enum", {"sphere", "cube", "plane"}}};
                for (auto key : {"state", "widget", "animation"})
                    properties[key] = {{"type", "string"}};
                properties["seconds"] = {{"type", "number"}};
            }
            if (op == "move" || op == "duplicate")
                entry["description"] =
                    entry["description"].get<std::string>() +
                    ". For assets use asset and destination path with the same extension. Save drafts first. For "
                    "editable assets pass revision from read.";
            else if (op == "describe")
                entry["description"] = "Show an operation by name, an asset by path or defaults by kind. Choose " +
                                       Choices(&AssetAdapter::Kind);
            else if (op != "validate" && op != "simulate")
                entry["description"] = entry["description"].get<std::string>() +
                                       " For assets use asset (path or ID). Edits require revision from read.";
        }
    }

    bool AssetDocuments::Handles(const std::string& op, const Json& args)
    {
        if (op == "batch" && args.value("save", false))
            return true;
        if (op == "batch" && args.contains("steps") && args.at("steps").is_array())
            for (const auto& step : args.at("steps"))
                if (step.is_object() && step.value("op", "") != "batch" && Handles(step.value("op", ""), step))
                    return true;
        if (op == "describe")
            for (const auto& adapter : Adapters)
                if (args.contains("kind") || args.value("name", "") == adapter.Kind)
                    return true;
        if (op == "create" && args.contains("path"))
            return true;
        static const std::set<std::string> operations {"describe",
                                                       "capture",
                                                       "open",
                                                       "read",
                                                       "create",
                                                       "write",
                                                       "add",
                                                       "remove",
                                                       "reorder",
                                                       "undo",
                                                       "redo",
                                                       "revert",
                                                       "validate",
                                                       "explain",
                                                       "simulate",
                                                       "timeline_tracks",
                                                       "timeline_fade_set",
                                                       "timeline_script_set",
                                                       "move",
                                                       "duplicate",
                                                       "save"};
        return args.contains("asset") && operations.count(op);
    }

    const AssetDocument* AssetDocuments::Find(const Path& file) const
    {
        if (Panel)
            return Panel(file, false);
        auto it = Documents.find(file);
        return it == Documents.end() ? nullptr : &it->second;
    }

    struct AssetDocuments::FileEdit
    {
        std::string               From, To, Digest;
        SourceAssetID             Identity;
        SourceImportConfiguration Import;
        bool                      Copy = false, Reversed = false;
        std::vector<std::byte>    Source, Sidecar;
        bool                      Alone = false;
        std::vector<Path>         Related;
    };

    struct AssetDocuments::Batch
    {
        struct Entry
        {
            AssetDocument* Target = nullptr;
            AssetDocument  Draft;
            std::string    PathName, Revision;
            bool           Create = false, Save = false;
        };
        std::map<Path, Entry>           Entries;
        std::vector<SourceChange>       Sidecars;
        J                               Products   = J::array();
        size_t                          SceneSteps = 0;
        std::optional<ImporterRegistry> Importers;
    };

    AssetDocuments::Json AssetDocuments::RunCode(const Path&        root,
                                                 Scene*             scene,
                                                 SceneHistory*      history,
                                                 const std::string& name,
                                                 const Json&        args,
                                                 bool               fullAccess,
                                                 bool               playing)
    {
        Require(fullAccess, "Running code requires --access all");
        Require(!playing, "Stop Play before running editor code");
        Require(args.is_object(), "Expected an object of named arguments");
        SceneSnapshot before;
        if (scene)
            before = scene->Capture();
        SceneHistory scratch;
        Batch        drafts;
        J            changes   = J::array();
        auto         operation = [&](const std::string& text) -> std::string {
            try
            {
                auto                               request = J::parse(text);
                const auto                         op      = request.at("name").get<std::string>();
                auto&                              input   = request.at("args");
                static const std::set<std::string> reads {
                    "read", "find", "fields", "components", "overrides", "validate"};
                static const std::set<std::string> edits {"write",
                                                          "create",
                                                          "delete",
                                                          "add",
                                                          "remove",
                                                          "reset",
                                                          "rename",
                                                          "active",
                                                          "insert",
                                                          "erase",
                                                          "reorder",
                                                          "move",
                                                          "duplicate",
                                                          "place",
                                                          "attach_script",
                                                          "add_sound"};
                Require((reads.count(op) || edits.count(op)) && input.value("path", "").rfind("Project.", 0) != 0,
                        "Editor code can only read and edit scenes and asset drafts. Cannot call " + op);
                Require((scene && history) || (reads.count(op) && Handles(op, input)),
                        "Open a scene before editing or reading scene objects");
                J row;
                if (Handles(op, input))
                {
                    Require(reads.count(op) || op == "write" || op == "add" || op == "remove" || op == "reorder",
                            "Edit an existing asset draft. Create or move files separately");
                    CheckArguments(op, input);
                    row = Apply(root, scene, op, input, &drafts);
                }
                else
                    row = SceneOperations::Apply(*scene, scratch, op, input, OperationAccess::Edit, Rows, {}, this);
                if (edits.count(op))
                    changes.push_back({{"op", op}, {"args", input}, {"result", row}});
                return row.dump();
            }
            catch (const std::exception& error)
            {
                return J {{"error", error.what()}}.dump();
            }
        };
        try
        {
            J request = {{"name", name}, {"args", args}};
            if (name == "cs_run")
            {
                auto sdk = ScriptBuild::Arguments(root.parent_path() / "Scripts/GameScripts.csproj",
                                                  ScriptBuild::Config::Release);
                Require(!sdk.empty(), "Install the .NET SDK to run C#");
                request["sdk"] = sdk.front();
            }
            auto raw = ScriptEngine::AgentCommand(request.dump(), operation);
            Require(!raw.empty(), "No managed reply. Build scripts first and keep results below 8 MiB");
            auto result = J::parse(raw);
            if (result.contains("error"))
            {
                if (scene && !(before == scene->Capture()))
                    scene->Restore(before);
                result["changes"] = J::array();
                return result;
            }
            result["changes"] = changes;
            EditorLink::EncodeResult(result);
            if (changes.empty())
                return result;
            struct Delta
            {
                Path        File;
                std::string Expected, Replacement, Disk;
            };
            std::vector<Delta> deltas;
            for (auto& [file, entry] : drafts.Entries)
            {
                auto* target = Find(file);
                Require(target && target->Revision() == entry.Revision,
                        "Asset changed. Read " + entry.PathName + " again");
                if (target->Current != entry.Draft.Current)
                    deltas.push_back({file, target->Current, std::move(entry.Draft.Current), target->Disk});
            }
            std::function<void()> swapAssets;
            if (!deltas.empty())
            {
                swapAssets = [this, deltas = std::move(deltas), initial = true]() mutable {
                    std::vector<AssetDocument*> targets;
                    std::string                 skipped;
                    for (auto it = deltas.begin(); it != deltas.end();)
                    {
                        auto& delta = *it;
                        try
                        {
                            auto* doc = Panel ? Panel(delta.File, false) : WorkingCopy(delta.File, false);
                            Require(doc && !doc->UserEdited && !doc->Timeline && doc->Current == delta.Expected &&
                                        doc->Disk == delta.Disk && delta.Disk == ReadSource(delta.File),
                                    "Asset changed or closed");
                            targets.push_back(doc);
                            ++it;
                        }
                        catch (const std::exception& error)
                        {
                            if (initial)
                                throw std::runtime_error(delta.File.u8string() + ": " + error.what());
                            skipped += " " + delta.File.u8string() + " (" + error.what() + ")";
                            it = deltas.erase(it);
                        }
                    }
                    initial = false;
                    if (!skipped.empty() && Log::GetCoreLogger())
                        CORE_WARN("Left these assets unchanged: {}", skipped);
                    for (size_t i = 0; i < targets.size(); ++i)
                    {
                        targets[i]->Current = deltas[i].Replacement;
                        ++targets[i]->Generation;
                        std::swap(deltas[i].Expected, deltas[i].Replacement);
                    }
                    if (RefreshPanel)
                        for (const auto& delta : deltas)
                            RefreshPanel(delta.File);
                };
                swapAssets();
            }
            std::function<void(Scene&, bool)> restore;
            if (swapAssets)
                restore = [swap = std::move(swapAssets)](Scene&, bool) mutable { swap(); };
            if (restore || !(before == scene->Capture()))
                history->RecordTool(*scene, "AI " + name, {}, {}, {}, before, true, std::move(restore));
            return result;
        }
        catch (...)
        {
            if (scene && !(before == scene->Capture()))
                scene->Restore(before);
            throw;
        }
    }

    AssetDocuments::Json
    AssetDocuments::Call(const Path& root, Scene* scene, const std::string& op, const Json& args, bool playing)
    {
        if (op != "batch")
            return Apply(root, scene, op, args, nullptr, playing);
        Require(!playing, "Stop Play before editing a batch of assets and scene objects");
        Batch                              batch;
        J                                  steps = J::array(), assets = J::array(), paths = J::array();
        bool                               saveScene = false;
        const bool                         save      = args.value("save", false);
        std::map<std::string, std::string> aliases;
        std::set<std::string>              names;
        size_t                             index = 0;
        for (auto step : args.at("steps"))
        {
            const auto action = StringField(step, "op");
            try
            {
                Require(action != "batch", "Use a single list of steps");
                if (step.contains("as"))
                {
                    const auto alias = StringField(step, "as");
                    Require(!alias.empty() && names.insert(alias).second, "Use a unique alias. Got '" + alias + "'");
                }
                if (!Handles(action, step))
                {
                    Require(step.value("path", "").rfind("Project.", 0) != 0, "Edit project settings separately");
                    if (action == "save")
                    {
                        Require(step.size() == 1, "Use save without arguments for the current scene");
                        saveScene = true;
                    }
                    else
                        steps.push_back(step);
                }
                else
                {
                    Require(action == "create" || action == "write" || action == "add" || action == "remove" ||
                                action == "reorder" || action == "save",
                            "Use create, write, add, remove, reorder or save in an asset batch");
                    if (step.contains("asset"))
                    {
                        const auto key = StringField(step, "asset");
                        if (!key.empty() && key.front() == '$')
                        {
                            Require(aliases.count(key), "Unknown asset alias " + key + ". Create the asset first");
                            step["asset"] = aliases.at(key);
                        }
                    }
                    auto input = step;
                    input.erase("as");
                    input.erase("op");
                    CheckArguments(action, input);
                    batch.SceneSteps = steps.size();
                    auto row         = Apply(root, scene, action, step, &batch);
                    if (step.contains("as"))
                    {
                        const auto alias = "$" + StringField(step, "as");
                        Require(action == "create" && alias.size() > 1 &&
                                    aliases.emplace(alias, row.at("asset").get<std::string>()).second,
                                "Use a unique alias on create");
                    }
                }
            }
            catch (const std::exception& error)
            {
                throw std::invalid_argument("steps[" + std::to_string(index) + "] " + action + ": " + error.what());
            }
            ++index;
        }
        saveScene |= save && !steps.empty();
        // Recheck inheritance and child sequences after later edits in the same batch.
        for (const auto& [file, entry] : batch.Entries)
            if ((file.extension() == ".material" || file.extension() == ".timeline") &&
                (entry.Create || entry.Save || save))
                Apply(root, scene, "save", {{"asset", entry.PathName}, {"revision", entry.Revision}}, &batch);
        auto changes = std::move(batch.Sidecars);
        for (auto& [file, entry] : batch.Entries)
        {
            auto& draft = entry.Draft;
            if (entry.Create)
            {
                auto final = std::move(draft.Current);
                draft.Reset(draft.Disk, draft.Saved);
                draft.Commit(std::move(final));
            }
            else
            {
                Require(entry.Target->Revision() == entry.Revision && ReadSource(file) == draft.Disk,
                        "Asset changed during the batch. Read " + entry.PathName + " again");
                auto next = *entry.Target;
                next.Commit(std::move(draft.Current));
                draft = std::move(next);
            }
            if (entry.Create || ((save || entry.Save) && draft.Dirty()))
            {
                changes.push_back(
                    {file, entry.Create ? std::nullopt : std::optional<std::string>(draft.Disk), draft.Current});
                paths.push_back(entry.PathName);
                draft.Disk = draft.Saved = draft.Current;
                ++draft.Generation;
            }
            assets.push_back({{"asset", entry.PathName},
                              {"revision", draft.Revision()},
                              {"dirty", draft.Dirty()},
                              {"hadUnsavedChanges", entry.Target && entry.Target->Dirty()}});
        }
        auto publish = [&] {
            if (saveScene)
            {
                Require(bool(StageScene), "Open a scene before saving it");
                StageScene(changes);
            }
            SaveSources(Imports ? Imports->GetConfig().RootDirectory : root, changes);
        };
        J result = J::object();
        if (steps.empty() && !saveScene)
            publish();
        else
        {
            Require(scene && SceneBatch, "Open a scene before editing scene objects");
            auto rows = [&] {
                auto all = Rows ? Rows() : J::array();
                for (const auto& product : batch.Products)
                    all.push_back(product);
                for (auto& row : all)
                    for (const auto& [file, entry] : batch.Entries)
                        if (file.extension() == ".timeline" && row.at("source_path") == entry.PathName)
                            row["timelineDraft"] = entry.Draft.Current;
                return all;
            };
            result = SceneBatch(
                {{"steps", steps}, {"summary", args.value("summary", false)}, {"save", saveScene}}, rows, publish);
        }
        for (auto& [file, entry] : batch.Entries)
        {
            auto* target = entry.Create ? (Panel ? Panel(file, true) : &Documents[file]) : entry.Target;
            Require(target, "Saved but could not open " + entry.PathName);
            *target = std::move(entry.Draft);
            if (RefreshPanel)
                RefreshPanel(file);
        }
        if (assets.size() == 1)
            result.update(assets.front());
        result["assets"]  = assets;
        result["applied"] = index;
        if (!paths.empty())
        {
            result["saved"] = paths;
            if (Build)
                result["build"] = Build(paths);
        }
        return result;
    }

    AssetDocuments::Json AssetDocuments::Apply(const Path&        root,
                                               Scene*             scene,
                                               const std::string& op,
                                               const Json&        args,
                                               Batch*             batch,
                                               bool               playing)
    {
        if (op == "describe" && !args.contains("asset"))
        {
            const auto kind = StringField(args, args.contains("kind") ? "kind" : "name");
            for (const auto& adapter : Adapters)
                if (kind == adapter.Kind)
                    return adapter.Describe();
            throw std::invalid_argument("Unknown asset kind " + kind + ". Choose " + Choices(&AssetAdapter::Kind));
        }
        Require(!root.empty(), "Open a project before editing assets");
        auto history =
            (op == "undo" || op == "redo") ? FileHistory.find(args.value("revision", "")) : FileHistory.end();
        const bool transfer = op == "move" || op == "duplicate" || history != FileHistory.end();
        const bool create   = op == "create";
        const bool read = op == "read" || op == "open" || op == "describe" || op == "validate" || op == "simulate" ||
                          op == "capture" || op == "explain" || op == "timeline_tracks";
        Require(!args.contains("entity") && !args.contains("scene") && !args.contains("component"),
                "Choose either an asset or a scene target");
        if (op == "write" || op == "add" || op == "remove")
            Require(args.contains("path") && (op == "remove" || args.contains("value")),
                    "Specify a field path and a value for write or add, or just the path for remove");
        std::string path = args.contains("asset") ? StringField(args, "asset") : StringField(args, "path");
        J           rows;
        auto        products = [&]() -> const J& {
            if (rows.is_null())
            {
                rows = Rows ? Rows() : J::array();
                if (batch)
                    for (const auto& product : batch->Products)
                        rows.push_back(product);
            }
            return rows;
        };
        if (!create && !AdapterFor(fs::u8path(path)))
        {
            for (const auto& item : products())
                if (!path.empty() && (item.at("id") == path || item.at("source_id") == path))
                {
                    path = item.at("source_path").get<std::string>();
                    break;
                }
        }
        const auto  relative = fs::u8path(path);
        const auto* adapter  = AdapterFor(relative);
        Require(AssetPath(relative).IsValid() && (adapter || transfer) && path.find('\0') == path.npos,
                "Choose an asset path relative to the asset folder ending in " + Choices(&AssetAdapter::Extension));
        Require(op != "explain" || relative.extension() == ".vfxsystem", "Choose a .vfxsystem to explain");
        const AssetPath sourcePath(relative);
        path           = sourcePath.ToString();
        auto directory = ResolvePath(root);
        if (path.rfind("Plugins/", 0) == 0)
        {
            const auto end = path.find('/', 8);
            Require(Resolve && ReadOnly && end != path.npos, "Choose a mounted plugin asset");
            const AssetPath prefix(fs::u8path(path.substr(0, end)));
            directory = ResolvePath(Resolve(prefix));
            Require(directory != ResolvePath(root / prefix.GetPath()), "Unknown plugin " + prefix.ToString());
        }
        Require(read || !playing || relative.extension() != ".timeline", "Stop Play before editing a timeline");
        Require(read || !playing ||
                    (relative.extension() != ".kui" && relative.extension() != ".kuistyle" &&
                     relative.extension() != ".kstrings"),
                "Stop Play before editing UI");
        Require(read || !ReadOnly || !ReadOnly(sourcePath), "Plugin content is read-only. Choose a project asset");
        const auto requested = Resolve ? Resolve(sourcePath) : root / relative;
        const auto file      = ResolvePath(requested);
        Require(!RelativePathWithin(file, directory).empty() && AdapterFor(file) == adapter &&
                    !fs::is_symlink(requested),
                "Use an asset inside the project asset folder");
        AssetContext context {*this,
                              scene,
                              root,
                              file,
                              path,
                              products,
                              [this, batch](const Path& location) -> const AssetDocument* {
                                  if (batch && batch->Entries.count(location))
                                      return &batch->Entries.at(location).Draft;
                                  return Find(location);
                              },
                              batch != nullptr};
        J            result;
        if (transfer)
        {
            Require(!args.contains("related") ||
                        (op == "move" && (args.at("related") == "alone" || args.at("related") == "together")),
                    "For a move choose related=together or related=alone");
            Require(Imports && args.contains("asset"), "Choose a source asset and a destination path");
            Browser::AssetFileOperations files(Imports);
            const bool                   stepping = history != FileHistory.end();
            auto                         edit     = stepping ? history->second : std::make_shared<FileEdit>();
            if (!stepping)
            {
                edit->From = path;
                edit->To   = AssetPath(fs::u8path(StringField(args, "path"))).ToString();
                edit->Copy = op == "duplicate";
                edit->Alone = args.value("related", "") == "alone";
            }
            else
            {
                Require(edit->Reversed == (op == "redo") &&
                            path == (edit->Reversed && !edit->Copy ? edit->From : edit->To),
                        "Use the path and revision returned by the previous file operation");
            }
            const AssetPath destination(fs::u8path(op == "undo" && !edit->Copy ? edit->From : edit->To));
            Require(destination.IsValid() && destination.GetPath().extension() == file.extension() &&
                        destination.ToString().find('\0') == std::string::npos && (!ReadOnly || !ReadOnly(destination)),
                    "Choose a writable asset path with the same extension");
            const auto target    = ResolvePath(Imports->ResolveSourcePath(destination));
            const bool restoring = edit->Copy && op == "redo";
            if (adapter)
            {
                const auto* open = context.Lookup(file);
                Require(!open || !open->Dirty(), "Save or revert " + path + " first");
                if (!stepping)
                {
                    const auto    disk = ReadSource(file);
                    AssetDocument source;
                    if (!open || open->Current.empty())
                    {
                        source.Reset(disk, adapter->Normalize(disk));
                        open = &source;
                    }
                    Require(open->Disk == disk && args.contains("revision") && args.at("revision") == open->Revision(),
                            "Read " + path + " for its current revision");
                }
                const auto* other = context.Lookup(target);
                Require(!other || !other->Dirty(), "Save or revert the destination draft first");
            }
            if (!restoring)
            {
                const auto source = files.FindSource(file);
                Require(source && fs::is_regular_file(file), "Choose an existing source asset");
                if (stepping)
                    Require(source->sourceAssetID == edit->Identity,
                            "The source identity changed. Read " + path + " again");
                if (edit->Copy)
                {
                    auto data = Checked(ReadProductFile(file, fs::file_size(file)));
                    if (stepping)
                    {
                        const auto meta    = Path(file) += ".kmeta";
                        const auto current = Checked(SourceAssetMetaSerializer::Load(meta, sourcePath));
                        Require(current.sourceAssetID == edit->Identity &&
                                    current.Import.Importer == edit->Import.Importer &&
                                    current.Import.Settings == edit->Import.Settings &&
                                    edit->Digest == ComputeContentDigest(data),
                                "The copy changed. Keep it or move it to another name");
                        Require(Checked(files.PlanDelete({file})).Dependents.empty(),
                                "Other assets use this copy. Remove their references first");
                        if (scene)
                            for (auto id : scene->GetReferencedAssets())
                                Require(id.GetSourceID() != edit->Identity,
                                        "The scene uses this copy. Remove the reference first");
                        edit->Source  = std::move(data);
                        edit->Sidecar = Checked(ReadProductFile(meta));
                    }
                    else
                        edit->Digest = ComputeContentDigest(data);
                }
            }
            files.Moved = [&](const Path& from, const Path& to) {
                if (Moved)
                    Moved(from, to);
                auto node = Documents.extract(from);
                if (!node.empty())
                {
                    Documents.erase(to);
                    node.key() = to;
                    Documents.insert(std::move(node));
                }
            };
            const bool removing = edit->Copy && op == "undo";
            if (removing)
                Checked(files.Delete({file}));
            else if (restoring)
            {
                Checked(files.RestoreCopy(target, edit->Source, edit->Sidecar));
                edit->Source  = {};
                edit->Sidecar = {};
            }
            else if (edit->Copy || edit->Alone)
                Checked(files.Transfer(file, target, edit->Copy));
            else
            {
                const auto related = Checked(files.Related({file}));
                if (stepping)
                    Require(related == edit->Related, "Related files changed. Review the move again.");
                if (related.empty())
                    Checked(files.Transfer(file, target, false));
                else
                {
                    std::string names;
                    auto        base = file.parent_path();
                    for (const auto& other : related)
                    {
                        names += "\n" + other.lexically_relative(directory).generic_u8string();
                        while (RelativePathWithin(other, base).empty() && base != directory)
                            base = base.parent_path();
                    }
                    Require(stepping || args.value("related", "") == "together",
                            "These files use relative paths. Choose related=together or related=alone:" + names);
                    auto       folder = target;
                    const auto suffix = file.lexically_relative(base);
                    for (const auto& part : suffix)
                        folder = folder.parent_path();
                    Require(!folder.empty() && folder / suffix == target,
                            "Keep the relative path " + suffix.generic_u8string() + " or choose related=alone");
                    for (const auto& other : related)
                        for (const auto& location : {other, folder / other.lexically_relative(base)})
                        {
                            const auto* draft = context.Lookup(location);
                            Require(!draft || !draft->Dirty(), "Save or revert " + location.u8string() + " first");
                        }
                    auto moved = Checked(files.MoveTogether({file}, folder, related));
                    edit->Related.assign(moved.begin() + 1, moved.end());
                    std::sort(edit->Related.begin(), edit->Related.end());
                }
            }
            if (!stepping)
            {
                const auto transferred = files.FindSource(target);
                Require(bool(transferred), "File transferred but not registered. Check " + destination.ToString());
                edit->Identity = transferred->sourceAssetID;
                edit->Import   = transferred->Import;
            }
            else
                FileHistory.erase(history);
            edit->Reversed      = op == "undo";
            const auto revision = SourceAssetID::Generate().ToString();
            FileHistory.emplace(revision, edit);
            result = {{"asset", destination.ToString()},
                      {"previous", path},
                      {"revision", revision},
                      {"source_id", edit->Identity.ToString()},
                      {"removed", removing}};
            if (!removing && target.extension() != ".kans")
            {
                result["saved"] = J::array({destination.ToString()});
                if (Build)
                    result["build"] = Build(result.at("saved"));
            }
            return result;
        }
        std::string created;
        if (create)
        {
            Require(StringField(args, "kind") == adapter->Kind, std::string("Choose kind ") + adapter->Kind);
            const auto* existing = context.Lookup(file);
            Require(!existing || !existing->Dirty(), "Unsaved draft. Save or revert " + path + " first");
            Require(!fs::exists(fs::symlink_status(file)) && !fs::exists(fs::symlink_status(Path(file) += ".kmeta")) &&
                        (!batch || !batch->Entries.count(file)),
                    "Choose an unused asset path. " + path + " already exists");
            created = adapter->Apply(context, op, args, {}, result).value();
            Require(created.size() <= SourceSizeLimit(file), "Source exceeds the importer size limit for " + path);
            if (batch)
            {
                if (!batch->Importers)
                    batch->Importers = Checked(Imports ? Imports->CreateImporters() : CreateDefaultImporterRegistry());
                auto importer = Checked(batch->Importers->Resolve(file));
                auto product  = importer.Importer->GetRootProduct(file);
                Require(bool(product), "No root product for " + path);
                SourceAssetMetadata metadata;
                metadata.Path          = sourcePath;
                metadata.sourceAssetID = SourceAssetID::Generate();
                metadata.LocalIDs      = Checked(AllocateLocalIDs({}, {product->Key}));
                const auto sidecar     = Path(file) += ".kmeta";
                batch->Sidecars.push_back(
                    {sidecar, std::nullopt, Checked(SourceAssetMetaSerializer::Encode(sidecar, metadata))});
                const AssetID id(metadata.sourceAssetID, metadata.LocalIDs.at(product->Key));
                J             row = {{"id", id.ToString()},
                                     {"source_id", metadata.sourceAssetID.ToString()},
                                     {"type", AssetTypeName(product->Type)},
                                     {"source_path", path},
                                     {"available", batch->SceneSteps}};
                if (args.contains("as"))
                    row["alias"] = "$" + StringField(args, "as");
                batch->Products.push_back(row);
            }
            else if (auto error = WriteEditorSource(file, created, false))
                throw std::runtime_error(error->Message);
        }

        auto*      entry = batch ? &batch->Entries[file] : nullptr;
        const bool first = entry && entry->PathName.empty();
        if (first)
        {
            entry->PathName = path;
            entry->Create   = create;
        }
        auto* panel = Panel && !(entry && entry->Create) ? Panel(file, entry || !read || op == "open") : nullptr;
        Require(!entry || !Panel || panel || entry->Create, "Cannot open " + path);
        Require(!Panel || read || panel || (entry && entry->Create), "Cannot open " + path + ". Check the source file");
        AssetDocument temporary;
        auto&         original = panel ? *panel : Panel || (entry && entry->Create) ? temporary : Documents[file];
        const bool missing = original.Dirty() && (op == "save" || read || (original.Disk.empty() && op != "revert")) &&
                             !fs::exists(file);
        const auto    disk     = create                 ? created :
                                 entry && entry->Create ? entry->Draft.Disk :
                                 missing                ? original.Disk :
                                                          ReadSource(file);
        if ((!entry || first) &&
            (create || original.Current.empty() || (read && !panel && !original.Dirty() && original.Disk != disk)))
            original.Reset(disk, adapter->Normalize(disk));
        if (first)
        {
            entry->Target   = create ? nullptr : &original;
            entry->Revision = original.Revision();
            entry->Draft    = original;
            entry->Draft.Undo.clear();
            entry->Draft.Redo.clear();
        }
        auto&      doc     = entry ? entry->Draft : original;
        const bool changed = doc.Disk != disk;
        if (!read && !create)
        {
            Require(!doc.UserEdited || op == "undo" || op == "redo",
                    "Unsaved editor changes. Save or revert " + path + " in the editor first");
            Require(
                (entry && entry->Create && !args.contains("revision")) ||
                    (args.contains("revision") && args.at("revision") == (entry ? entry->Revision : doc.Revision())),
                "Revision changed or missing. Read " + path +
                    " again and pass its revision. In a batch use the starting revision on every edit");
            Require(!changed || op == "revert", Conflict);
        }
        const bool wasDirty = doc.Dirty();
        if (op == "undo" || op == "redo")
        {
            auto& historySteps = op == "redo" ? doc.Redo : doc.Undo;
            if (!historySteps.empty())
                if (const auto* typed = std::get_if<AssetDocument::TimelineState>(&historySteps.back()))
                    historySteps.back() = TimelineImporter::SerializeSource(**typed);
            doc.Step(op == "redo");
            doc.UserEdited = doc.UserEdited && doc.Dirty();
        }
        else if (op == "revert")
            doc.Reset(disk, adapter->Normalize(disk));
        else if (!create && op != "open")
        {
            if (auto next = adapter->Apply(context, op, args, doc.Current, result))
            {
                Require(next->size() <= SourceSizeLimit(file), "Source exceeds the importer size limit for " + path);
                if (entry)
                    doc.Current = std::move(*next);
                else
                    doc.Commit(std::move(*next));
            }
            if (op == "describe")
                return result;
            if (op == "capture")
            {
                result["revision"] = doc.Revision();
                return result;
            }
            if (op == "save" && entry)
                entry->Save = true;
            else if ((op == "save" || op == "timeline_fade_set" || op == "timeline_script_set") && doc.Dirty())
                if (auto error = doc.Save(file, doc.Current))
                    throw std::runtime_error(error->Message);
        }
        if (!entry && panel && !read && RefreshPanel)
            RefreshPanel(file);
        if (op == "timeline_script_set" || op == "timeline_fade_set")
            result["saved"] = J::array({path});
        if (!entry && (create || op == "save" || result.contains("saved")) && Build)
            result["build"] = Build(J::array({path}));
        result["asset"]    = path;
        result["revision"] = doc.Revision();
        result["dirty"]    = doc.Dirty();
        if (wasDirty)
            result["hadUnsavedChanges"] = true;
        if (doc.UserEdited)
            result["unsavedEditorChanges"] = true;
        if ((changed || (missing && read)) && op != "revert")
            result["diskChanged"] = true;
        return result;
    }
} // namespace Kans
