#include "EntityNames.h"
#include <charconv>
#include <optional>
#include <string_view>
#include <vector>

namespace Kans
{
    namespace
    {
        std::optional<size_t> ReadNumber(std::string_view& text)
        {
            size_t     value  = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (parsed.ec != std::errc {})
                return std::nullopt;
            text.remove_prefix(size_t(parsed.ptr - text.data()));
            return value;
        }
        // "<length>:<name>" at the start of the text.
        std::optional<std::string_view> ReadName(std::string_view& text)
        {
            const auto length = ReadNumber(text);
            if (!length || text.empty() || text.front() != ':' || *length > text.size() - 1)
                return std::nullopt;
            const auto name = text.substr(1, *length);
            text.remove_prefix(1 + *length);
            return name;
        }
    } // namespace

    std::string EntityLabel(const std::string& stored)
    {
        constexpr std::string_view Mesh = "mesh:", Material = ":material:";
        std::string_view           text(stored);
        if (text.substr(0, Mesh.size()) != Mesh)
            return stored;
        text.remove_prefix(Mesh.size());
        const auto mesh = ReadName(text);
        if (!mesh || mesh->empty() || text.substr(0, Material.size()) != Material)
            return stored;
        text.remove_prefix(Material.size());
        const auto material = ReadName(text);
        if (!material)
            return stored;
        std::string label(*mesh);
        if (label.size() > 2 && label.compare(label.size() - 2, 2, "-0") == 0)
            label.resize(label.size() - 2);
        if (!material->empty())
            label += " \xC2\xB7 " + std::string(*material);
        // What the importer added to make two equal keys different: where the mesh hangs, and a count.
        while (!text.empty() && text.front() == ':')
        {
            text.remove_prefix(1);
            const auto place = ReadName(text);
            if (!place)
                return stored;
            label += " (" + std::string(*place) + ")";
        }
        if (!text.empty() && text.front() == '#')
        {
            text.remove_prefix(1);
            const auto occurrence = ReadNumber(text);
            if (!occurrence)
                return stored;
            label += " " + std::to_string(*occurrence + 1);
        }
        return text.empty() ? label : stored;
    }

    std::string EntityLabel(Entity entity) { return EntityLabel(entity.GetComponent<TagComponent>().Tag); }

    std::string PrefabFieldLabel(const std::string& path)
    {
        auto name = path.substr(path.find_last_of('.') + 1);
        if (path.find(".Materials.") != std::string::npos)
            return "Material " + name;
        if (name.size() > 9 && name.compare(name.size() - 9, 9, "Component") == 0)
            name.resize(name.size() - 9);
        return name;
    }
} // namespace Kans
