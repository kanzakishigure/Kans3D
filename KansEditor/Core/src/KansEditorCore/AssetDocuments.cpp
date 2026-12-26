#include "AssetDocuments.h"
#include <set>
#include <yaml-cpp/yaml.h>
#include "Kans3D/Asset/Manager/AssetManager.h"
#include "Kans3D/Asset/Product/ContentDigest.h"
#include "Kans3D/Asset/Runtime/StandardShader.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "Kans3D/Core/FileSystem/PathResolution.h"
#include "Kans3D/Core/Utilities/YamlFields.h"
#include "Components/MaterialAssignment.h"
#include "UI/SourceBuild.h"

namespace Kans
{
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

        std::string ReadSource(const fs::path& file)
        {
            const auto data = Checked(ReadProductFile(file, 1024 * 1024));
            Require(!data.empty(), "Empty material file " + file.u8string());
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
                fields["textures." + name] = "Texture";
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

            MaterialView(const MaterialSource& source, AssetManager* assets)
            {
                AssetID                      shader = source.Shader;
                Ref<const MaterialDataAsset> parent;
                if (source.Parent.IsValid())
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
                if (parent)
                    Parent =
                        Checked(EditableMaterial(parent->GetData(), Shader ? Shader->GetData() : GetStandardShader()));
                Schema = Checked(DescribeMaterial(Data()));
            }

            const ShaderData* Data() const { return Shader ? &Shader->GetData() : nullptr; }

            MaterialData Validate(const MaterialSource& source) const
            {
                const auto effective = Parent ? Checked(ApplyMaterialOverrides(*Parent, source, Data())) : source;
                return Checked(ResolveMaterialSource(effective, Data()));
            }
        };

        J Reference(const J& rows, const std::string& key, const std::string& type)
        {
            J match;
            for (const auto& row : rows)
            {
                const auto path = row.at("source_path").get<std::string>();
                if (row.at("id") != key && path != key && fs::u8path(path).stem().u8string() != key)
                    continue;
                if (row.at("type") != type)
                    continue;
                Require(match.is_null(), "Ambiguous " + type + " " + key + ". Use a product ID");
                match = row;
            }
            Require(!match.is_null() && !match.at("id").get<std::string>().empty(),
                    "Expected a built " + type + " at " + key + ". Check its type or import it first");
            return match;
        }

        void Edit(J& values, const J& fields, const J& args, const std::string& op, const J& rows)
        {
            const auto path = args.at("path").get<std::string>();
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
                if (!(path == "shader" && value == "") &&
                    !(path.rfind("textures.", 0) == 0 && value.is_null() && values.contains("parent")))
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
                        path + " needs " + std::to_string(count) + " numbers");
                for (const auto& number : value)
                    Require(number.is_number() && (!field.contains("minimum") || number >= field.at("minimum")) &&
                                (!field.contains("maximum") || number <= field.at("maximum")),
                            path + " requires " + field.dump());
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
    } // namespace

    void AssetDocument::Reset(std::string disk, std::string snapshot)
    {
        UserEdited = false;
        Undo.clear();
        Redo.clear();
        Current = std::move(snapshot);
        Saved   = Current;
        Disk    = std::move(disk);
        ++Generation;
    }

    void AssetDocument::Commit(std::string snapshot)
    {
        if (snapshot == Current)
            return;
        Undo.push_back(std::move(Current));
        if (Undo.size() > 100)
            Undo.erase(Undo.begin());
        Redo.clear();
        Current = std::move(snapshot);
        ++Generation;
    }

    void AssetDocument::Step(bool redo)
    {
        auto& from = redo ? Redo : Undo;
        auto& to   = redo ? Undo : Redo;
        Require(!from.empty(), redo ? "Nothing to redo" : "Nothing to undo");
        to.push_back(std::move(Current));
        Current = std::move(from.back());
        from.pop_back();
        ++Generation;
    }

    void AssetDocument::MarkSaved()
    {
        UserEdited = false;
        Saved = Disk = Current;
        ++Generation;
    }

    std::string AssetDocument::Revision() const
    {
        std::string bytes = std::to_string(Generation) + "." + std::to_string(Disk.size()) + "." + Disk + Current;
        const auto* first = reinterpret_cast<const std::byte*>(bytes.data());
        return ComputeContentDigest({first, first + bytes.size()});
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
    CreateMaterialSource(const std::filesystem::path& directory, const std::string& stem, AssetID parent, bool unique)
    {
        for (int index = 0; index < 1000; ++index)
        {
            MaterialSource source;
            source.Parent        = parent;
            source.Name          = stem + (index ? std::to_string(index) : std::string());
            const auto      file = directory / std::filesystem::u8path(source.Name + ".material");
            std::error_code error;
            if (unique && std::filesystem::exists(file, error))
                continue;
            if (error)
                return AssetError {AssetErrorCode::IoError, "Cannot check " + file.u8string() + ". " + error.message()};
            if (auto failure = WriteEditorSource(file, SerializeMaterialSource(source), false))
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
        for (auto& entry : catalog)
        {
            const auto op = entry.at("name").get<std::string>();
            if (!Handles(op, {{"asset", "example.material"}}))
                continue;
            auto& schema        = entry["schema"];
            auto& properties    = schema["properties"];
            properties["asset"] = {{"type", "string"}};
            if (entry["access"] == "edit" && op != "create")
                properties["revision"] = {{"type", "string"}};
            if (op == "create" || op == "add" || op == "remove")
                properties["path"] = {{"type", "string"}};
            if (op == "create")
                properties["source"] = {{"type", "string"}};
            if (op == "describe")
                properties["kind"] = {{"type", "string"}};
            if (op == "open" || op == "create" || op == "describe" || op == "add" || op == "remove")
            {
                J alternatives = J::array({{{"required", schema.at("required")}}, {{"required", {"asset"}}}});
                if (op == "create")
                    alternatives.push_back({{"required", {"kind", "path"}}});
                if (op == "describe")
                    alternatives.push_back({{"required", {"kind"}}});
                schema["anyOf"]    = std::move(alternatives);
                schema["required"] = J::array();
            }
            if (op == "add")
                properties["value"] = J::object();
            if (op == "read")
                properties["uses"] = {{"type", "boolean"}};
            if (op == "capture")
                properties["shape"] = {{"type", "string"}, {"enum", {"sphere", "cube", "plane"}}};
            if (op == "describe")
                entry["description"] =
                    "Show an operation by name, a material by asset, or the defaults by kind material.";
            else if (op != "validate")
                entry["description"] = entry["description"].get<std::string>() +
                                       " For materials use asset (path or ID). Edits require revision from read.";
        }
    }

    bool AssetDocuments::Handles(const std::string& op, const Json& args)
    {
        if (op == "batch" && args.contains("steps") && args.at("steps").is_array())
            for (const auto& step : args.at("steps"))
                if (step.is_object() && step.contains("asset") && step.value("op", "") != "batch" &&
                    Handles(step.value("op", ""), step))
                    return true;
        if (op == "describe" && (args.value("name", "") == "material" || args.contains("kind")))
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
                                                       "undo",
                                                       "redo",
                                                       "revert",
                                                       "validate",
                                                       "save"};
        return args.contains("asset") && operations.count(op);
    }

    AssetDocuments::Json
    AssetDocuments::Call(const Path& root, Scene* scene, const std::string& op, const Json& args, bool playing)
    {
        if (op == "batch")
        {
            Require(!playing, "Stop Play before changing assets");
            const auto& first = args.at("steps").front();
            Require(first.contains("asset") && first.contains("revision"),
                    "A material batch needs an asset and revision on every step");
            const auto     asset    = first.at("asset").get<std::string>();
            const auto     revision = first.at("revision").get<std::string>();
            AssetDocument  staged;
            AssetDocument* target = nullptr;
            Path           file;
            AssetDocuments batch;
            batch.Rows     = Rows;
            batch.Assets   = Assets;
            batch.Resolve  = Resolve;
            batch.ReadOnly = ReadOnly;
            batch.Panel    = [&](const Path& path, bool) {
                if (!target)
                {
                    file   = path;
                    target = Panel ? Panel(file, true) : &Documents[file];
                    Require(target, "Cannot open " + asset);
                    Require(!target->UserEdited,
                            "Unsaved editor changes. Save or revert " + asset + " in the editor first");
                    if (target->Current.empty())
                    {
                        const auto disk = ReadSource(file);
                        target->Reset(disk, SerializeMaterialSource(Parse(disk)));
                    }
                    Require(target->Revision() == revision, "Revision changed. Read " + asset + " again");
                    staged.Reset(target->Disk, target->Current);
                    staged.Generation = target->Generation;
                }
                Require(path == file, "Use a single asset in this batch");
                return &staged;
            };
            for (auto step : args.at("steps"))
            {
                const auto action = step.at("op").get<std::string>();
                Require((action == "write" || action == "add" || action == "remove") &&
                            step.value("asset", "") == asset && step.value("revision", "") == revision,
                        "Batch edits must use write, add or remove on one asset at the same revision");
                if (target)
                    step["revision"] = staged.Revision();
                batch.Call(root, scene, action, step, false);
            }
            Require(target->Revision() == revision && ReadSource(file) == target->Disk,
                    "Asset changed during the batch");
            const bool dirty = target->Dirty();
            target->Commit(staged.Current);
            if (RefreshPanel)
                RefreshPanel(file);
            return {{"asset", asset},
                    {"revision", target->Revision()},
                    {"dirty", target->Dirty()},
                    {"hadUnsavedChanges", dirty}};
        }
        if (op == "describe" && !args.contains("asset"))
        {
            Require(args.value("kind", "material") == "material", "Available asset kind: material");
            return Description(Checked(DescribeMaterial(nullptr)));
        }
        Require(!root.empty(), "Open a project before editing assets");
        const bool create = op == "create";
        const bool read = op == "read" || op == "open" || op == "describe" || op == "validate" || op == "capture";
        Require(read || !playing, "Stop Play before changing an asset");
        Require(!args.contains("entity") && !args.contains("scene") && !args.contains("component"),
                "Choose either an asset or a scene target");
        if (op == "write" || op == "add" || op == "remove")
            Require(args.contains("path") && (op == "remove" || args.contains("value")),
                    "Specify a field path and a value for write or add, or just the path for remove");
        std::string path =
            args.contains("asset") ? args.at("asset").get<std::string>() : args.at("path").get<std::string>();
        J    rows;
        auto products = [&]() -> const J& {
            if (rows.is_null())
                rows = Rows ? Rows() : J::array();
            return rows;
        };
        if (!create && fs::u8path(path).extension() != ".material")
        {
            for (const auto& item : products())
                if (!path.empty() && (item.at("id") == path || item.at("source_id") == path))
                {
                    path = item.at("source_path").get<std::string>();
                    break;
                }
        }
        const auto relative = fs::u8path(path);
        Require(AssetPath(relative).IsValid() && relative.extension() == ".material" && path.find('\0') == path.npos,
                "Choose a .material path relative to the asset folder");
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
        Require(read || !ReadOnly || !ReadOnly(sourcePath), "Plugin content is read-only. Choose a project asset");
        const auto requested = Resolve ? Resolve(sourcePath) : root / relative;
        const auto file      = ResolvePath(requested);
        Require(!RelativePathWithin(file, directory).empty() && file.extension() == ".material" &&
                    !fs::is_symlink(requested),
                "Use a material inside the project asset folder");
        auto checkParents = [&](AssetID id) {
            std::set<std::string> visited {path};
            while (id.IsValid())
            {
                const auto row    = Reference(products(), id.ToString(), "Material");
                const auto parent = row.at("source_path").get<std::string>();
                Require(visited.insert(parent).second, "Material parent cycle at " + parent);
                const AssetPath parentPath(fs::u8path(parent));
                if (parentPath.GetPath().extension() != ".material")
                    break; // A model's embedded material has no authored parent.
                const auto location = ResolvePath(Resolve ? Resolve(parentPath) : root / parentPath.GetPath());
                Require(location != file, "A material cannot inherit from itself");
                const auto  existing = Documents.find(location);
                const auto* open     = Panel                       ? Panel(location, false) :
                                       existing != Documents.end() ? &existing->second :
                                                                     nullptr;
                id                   = Parse(open ? open->Current : ReadSource(location)).Parent;
            }
        };
        if (create)
        {
            Require(args.value("kind", "") == "material", "Choose kind material");
            AssetID parent;
            if (args.contains("source"))
                parent = AssetID::FromString(Reference(products(), args.at("source").get<std::string>(), "Material")
                                                 .at("id")
                                                 .get<std::string>());
            checkParents(parent);
            Checked(CreateMaterialSource(file.parent_path(), file.stem().u8string(), parent, false));
        }

        const auto    disk  = ReadSource(file);
        auto*         panel = Panel ? Panel(file, !read || op == "open") : nullptr;
        AssetDocument temporary;
        auto&         doc = panel ? *panel : Panel ? temporary : Documents[file];
        if (doc.Current.empty() || (read && !panel && !doc.Dirty() && doc.Disk != disk))
            doc.Reset(disk, SerializeMaterialSource(Parse(disk)));
        const bool changed = doc.Disk != disk;
        if (!read && !create)
        {
            Require(!doc.UserEdited, "Unsaved editor changes. Save or revert " + path + " in the editor first");
            Require(args.value("revision", "") == doc.Revision(),
                    "Revision changed or missing. Read " + path + " again");
            Require(!changed || op == "revert", "File changed on disk. Read " + path + " and revert before editing");
        }
        auto       source  = Parse(doc.Current);
        auto*      manager = Assets ? Assets() : nullptr;
        J          result;
        const bool wasDirty = doc.Dirty();
        if (op == "undo" || op == "redo")
            doc.Step(op == "redo");
        else if (op == "revert")
            doc.Reset(disk, SerializeMaterialSource(Parse(disk)));
        else if (!create && op != "open")
        {
            MaterialView view(source, manager);
            if (op == "describe")
                return Description(view.Schema);
            if (op == "capture")
            {
                Require(bool(Preview), "Material preview requires a renderer");
                result = Preview(view.Validate(source), view.Data(), args);
                result["revision"] = doc.Revision();
                return result;
            }
            if (op == "read")
            {
                const auto values = Values(source);
                if (args.contains("path"))
                {
                    const auto key = args.at("path").get<std::string>();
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
                    Require(scene, "Open a scene to list material slots");
                    const auto id =
                        AssetID::FromString(Reference(products(), path, "Material").at("id").get<std::string>());
                    result["uses"] = J::array();
                    for (const auto& use : FindMaterialUses(*scene, id, manager))
                        result["uses"].push_back({{"entity", std::to_string(uint64_t(use.Entity))},
                                                  {"name", use.EntityName},
                                                  {"slot", use.Slot},
                                                  {"slotName", use.SlotName},
                                                  {"overridden", use.Overridden}});
                }
            }
            else if (op == "validate" || op == "save")
            {
                checkParents(source.Parent);
                view.Validate(source);
                result["valid"] = true;
                if (op == "save" && doc.Dirty())
                {
                    Require(ReadSource(file) == doc.Disk, "File changed on disk. Read " + path + " again");
                    if (auto error = WriteEditorSource(file, doc.Current))
                        throw std::runtime_error(error->Message);
                    doc.MarkSaved();
                }
            }
            else
            {
                auto       values    = Values(source);
                const auto field     = args.at("path").get<std::string>();
                const bool reference = field == "shader" || field == "parent" || field.rfind("textures.", 0) == 0;
                Edit(values, Description(view.Schema).at("fields"), args, op, reference ? products() : rows);
                values["magic"]   = "KansMaterial";
                values["version"] = 4;
                auto next         = Parse(values.dump());
                checkParents(next.Parent);
                MaterialView candidate(next, manager);
                if (field == "shader")
                    next = DeclaredValues(std::move(next), candidate.Schema);
                candidate.Validate(next);
                doc.Commit(SerializeMaterialSource(next));
            }
        }
        if (panel && !read && RefreshPanel)
            RefreshPanel(file);
        if ((create || op == "save") && Build)
            result["build"] = Build(path);
        result["asset"]    = path;
        result["revision"] = doc.Revision();
        result["dirty"]    = doc.Dirty();
        if (wasDirty)
            result["hadUnsavedChanges"] = true;
        if (doc.UserEdited)
            result["unsavedEditorChanges"] = true;
        if (changed && op != "revert")
            result["diskChanged"] = true;
        return result;
    }
} // namespace Kans
