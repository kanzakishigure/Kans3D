#pragma once
#include <charconv>
#include <cstdint>
#include <nlohmann/json.hpp>
#include "Kans3D/Core/Utilities/YamlFields.h"

namespace Kans::AssetFields
{
    using J = nlohmann::json;
    inline void Check(bool ok, const std::string& message)
    {
        if (!ok)
            throw std::invalid_argument(message);
    }

    inline std::string Suggest(const std::string& name, const J& choices)
    {
        size_t      score = SIZE_MAX;
        std::string best;
        for (const auto& item : choices.items())
        {
            auto distance = YamlFields::Distance(name, item.key());
            if (distance < score)
                score = distance, best = item.key();
        }
        return best.empty() ? "" : ". Did you mean " + best + "?";
    }

    struct Field
    {
        J*          Value;
        J*          Parent = nullptr;
        std::string Key;
        size_t      Index     = SIZE_MAX;
        size_t      Layer     = SIZE_MAX;
        size_t      Parameter = SIZE_MAX;
        size_t      Motion    = SIZE_MAX;
    };

    inline Field Find(J& graph, const std::string& path, bool writing, const std::string& root = "graph")
    {
        Field field {&graph};
        if (path == root)
            return field;
        size_t start = 0;
        while (start < path.size())
        {
            auto end     = path.find_first_of(".[", start);
            field.Key    = path.substr(start, end - start);
            field.Parent = field.Value;
            field.Index  = SIZE_MAX;
            Check(field.Parent->is_object() && !field.Key.empty(), "Expected a field at " + path);
            if (!field.Parent->contains(field.Key) && !(writing && end == path.npos))
                throw std::invalid_argument("Unknown field " + field.Key + Suggest(field.Key, *field.Parent));
            field.Value = &(*field.Parent)[field.Key];
            if (end != path.npos && path[end] == '[')
            {
                auto close = path.find(']', end);
                Check(close != path.npos, "Close the index with ] in " + path);
                auto parsed = std::from_chars(path.data() + end + 1, path.data() + close, field.Index);
                if (root == "source" && field.Value->is_array() &&
                    (parsed.ec != std::errc() || parsed.ptr != path.data() + close))
                {
                    const auto name = path.substr(end + 1, close - end - 1);
                    field.Index     = SIZE_MAX;
                    for (size_t i = 0; i < field.Value->size(); ++i)
                    {
                        const auto& item = field.Value->at(i);
                        if (item.is_object() && (item.value("Name", "") == name || item.value("name", "") == name ||
                                                 item.value("Guid", "") == name || item.value("Op", "") == name))
                        {
                            Check(field.Index == SIZE_MAX, "Ambiguous name " + name + ". Use an index or GUID");
                            field.Index = i;
                        }
                    }
                    Check(!name.empty() && field.Index != SIZE_MAX, "No item named " + name + " at " + path);
                }
                else
                    Check(parsed.ec == std::errc() && parsed.ptr == path.data() + close && field.Value->is_array() &&
                              field.Index < field.Value->size(),
                          "Choose an existing zero-based index at " + path + " (count " +
                              std::to_string(field.Value->size()) + ")");
                if (field.Key == "parameters")
                    field.Parameter = field.Index;
                if (field.Key == "motions")
                    field.Motion = field.Index;
                if (field.Key == "layers")
                    field.Layer = field.Index;
                field.Parent = field.Value;
                field.Value  = &field.Value->at(field.Index);
                end          = close + 1;
            }
            if (end == path.npos || end == path.size())
                break;
            Check(path[end] == '.' && end + 1 < path.size(), "Use a path like layers[0].states[1].name");
            start = end + 1;
        }
        return field;
    }

    inline std::pair<size_t, size_t> MoveItem(J& list, const J& args)
    {
        Check(list.is_array(), "Choose a list to reorder");
        auto index = [&](const J& value) {
            Check(value.is_number_integer() && value.get<uint64_t>() < list.size(),
                  "Choose a zero-based index in a list of " + std::to_string(list.size()));
            return value.get<size_t>();
        };
        const auto from = index(args.at("index")), to = index(args.at("to"));
        auto       moving = std::move(list[from]);
        list.erase(from);
        list.insert(list.begin() + to, std::move(moving));
        return {from, to};
    }
} // namespace Kans::AssetFields
