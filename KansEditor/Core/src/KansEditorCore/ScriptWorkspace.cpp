#include "kspch.h"
#include <fstream>
#include "../../../../Kans3D/vendor/json/single_include/nlohmann/json.hpp"
#include "ScriptTools.h"

namespace Kans::ScriptTools
{
    namespace
    {
        // Mask comments in a scratch copy. Offsets still address the original JSONC.
        bool Merge(const Path&        path,
                   const std::string& version,
                   const std::string& key,
                   const std::string& field,
                   const std::string& id,
                   const std::string& item)
        {
            std::error_code ec;
            std::string     text = "{}\n";
            if (std::filesystem::exists(path, ec))
            {
                std::ifstream input(path, std::ios::binary);
                if (!input)
                    return false;
                text.assign(std::istreambuf_iterator<char>(input), {});
            }
            if (ec)
                return false;
            if (text.find('\0') != text.npos)
                return false;
            auto   clean = text;
            size_t depth = 0, array = std::string::npos;
            for (size_t i = 0; i < clean.size(); ++i)
            {
                char ch = clean[i];
                if (ch == '"')
                {
                    auto start = i++;
                    for (; i < clean.size() && clean[i] != '"'; ++i)
                        if (clean[i] == '\\')
                            ++i;
                    if (i >= clean.size())
                        return false;
                    if (depth == 1 && nlohmann::json::parse(clean.substr(start, i - start + 1), nullptr, false) == key)
                        array = i;
                }
                else if (ch == '/' && (clean[i + 1] == '/' || clean[i + 1] == '*'))
                {
                    bool block = clean[i + 1] == '*';
                    auto end   = clean.find(block ? "*/" : "\n", i + 2);
                    if (block && end == clean.npos)
                        return false;
                    end = end == clean.npos ? clean.size() : end + (block ? 2 : 0);
                    std::fill(clean.begin() + i, clean.begin() + end, ' ');
                    i = end - 1;
                }
                else if (ch == '{' || ch == '[')
                    ++depth;
                else if (ch == '}' || ch == ']')
                {
                    --depth;
                    auto prev = clean.find_last_not_of(" \t\r\n", i - 1);
                    if (prev != clean.npos && clean[prev] == ',')
                    {
                        auto before = clean.find_last_not_of(" \t\r\n", prev - 1);
                        if (before == clean.npos || clean[before] == '[' || clean[before] == '{')
                            return false;
                        clean[prev] = ' ';
                    }
                }
            }
            auto doc = nlohmann::json::parse(clean, nullptr, false);
            if (!doc.is_object())
                return false;
            std::string nl = text.find("\r\n") == text.npos ? "\n" : "\r\n";
            if (doc.contains(key))
            {
                if (!doc[key].is_array() || array == clean.npos)
                    return false;
                for (auto& entry : doc[key])
                {
                    if (field.empty() ? entry == id : (entry.contains(field) && entry[field] == id))
                        return true;
                }
                auto start = clean.find_first_not_of(": \t\r\n", array + 1);
                if (start == clean.npos || clean[start] != '[')
                    return false;
                text.insert(start + 1, nl + "    " + item + (doc[key].empty() ? nl + "  " : ","));
            }
            else
            {
                std::string prefix;
                if (!version.empty() && !doc.contains("version"))
                    prefix = nl + "  \"version\": \"" + version + "\",";
                text.insert(clean.find('{') + 1,
                            prefix + nl + "  \"" + key + "\": [" + nl + "    " + item + nl + "  ]" +
                                (doc.empty() ? nl : ","));
            }
            auto temp = path;
            temp += ".kans.tmp";
            std::ofstream output(temp, std::ios::binary);
            output << text;
            output.close();
            if (!output)
                return false;
            std::filesystem::rename(temp, path, ec);
            return !ec;
        }
    } // namespace
    Names ConfigureCode(const Path& root)
    {
        auto            dir = root / ".vscode";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        Names errors;
        auto  add = [&](auto file, auto version, auto key, auto field, auto id, auto item) {
            if (!Merge(dir / file, version, key, field, id, item))
                errors.push_back("Cannot parse or update " + (dir / file).u8string() + ". Left unchanged.");
        };
        add("launch.json",
            "0.2.0",
            "configurations",
            "name",
            "Kans: Attach",
#ifdef _WIN32
            R"({"name":"Kans: Attach","type":"coreclr","request":"attach","processName":"KansEditor.exe"})");
#else
            R"({"name":"Kans: Attach","type":"coreclr","request":"attach","processName":"KansEditor"})");
#endif
        add("tasks.json",
            "2.0.0",
            "tasks",
            "label",
            "Kans: Build",
            R"({"label":"Kans: Build","type":"process","command":"dotnet","args":["build","Scripts/GameScripts.csproj","-c","Debug"],"problemMatcher":"$msCompile"})");
        add("extensions.json", "", "recommendations", "", "ms-dotnettools.csharp", "\"ms-dotnettools.csharp\"");
        return errors;
    }
} // namespace Kans::ScriptTools
