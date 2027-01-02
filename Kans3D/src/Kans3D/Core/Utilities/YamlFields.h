#pragma once
#include <algorithm>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <yaml-cpp/yaml.h>

namespace Kans::YamlFields
{
    inline size_t Distance(std::string_view a, std::string_view b)
    {
        std::vector<size_t> costs(b.size() + 1);
        for (size_t j = 0; j < costs.size(); ++j)
            costs[j] = j;
        for (char c : a)
        {
            auto diagonal = costs[0]++;
            for (size_t j = 1; j < costs.size(); ++j)
            {
                auto replace        = diagonal + (c != b[j - 1]);
                diagonal            = costs[j];
                auto insertOrDelete = 1 + (costs[j] < costs[j - 1] ? costs[j] : costs[j - 1]);
                costs[j]            = replace < insertOrDelete ? replace : insertOrDelete;
            }
        }
        return costs.back();
    }

    template<class Names>
    std::string KeyError(const YAML::Node& key, const Names& allowed, bool duplicate)
    {
        const auto& name  = key.Scalar();
        const auto  line  = key.Mark().line;
        std::string where = line < 0 ? "" : "Line " + std::to_string(line + 1) + ": ";
        if (duplicate)
            return where + "Duplicate key '" + name + "'";
        std::string message = where + "Unknown key '" + name + "'";
        const char* closest = nullptr;
        size_t      best    = 0;
        for (const char* candidate : allowed)
        {
            const auto distance = Distance(name, candidate);
            if (!closest || distance < best)
            {
                closest = candidate;
                best    = distance;
            }
        }
        if (closest && best <= name.size() / 3)
            message += ". Did you mean '" + std::string(closest) + "'?";
        else if (closest)
        {
            message += ". Allowed keys include ";
            size_t count = 0;
            for (const char* candidate : allowed)
            {
                if (count == 8)
                    break;
                if (count++)
                    message += ", ";
                message += candidate;
            }
        }
        return message;
    }

    inline void Check(const YAML::Node& node, std::initializer_list<const char*> allowed)
    {
        std::set<std::string> seen;
        for (const auto& pair : node)
        {
            const auto& key = pair.first;
            if (!key.IsScalar())
                throw std::runtime_error("Expected a scalar field name");
            const auto& name      = key.Scalar();
            const bool  duplicate = !seen.insert(name).second;
            if (duplicate || std::find(allowed.begin(), allowed.end(), name) == allowed.end())
                throw std::runtime_error(KeyError(key, allowed, duplicate));
        }
    }
} // namespace Kans::YamlFields
